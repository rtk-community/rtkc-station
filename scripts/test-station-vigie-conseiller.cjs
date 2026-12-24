// SPDX-License-Identifier: AGPL-3.0-or-later
// Seules les pages et ressources Vigie du banc sont lues. Toutes les API sont en mémoire.
'use strict';
const assert = require('node:assert/strict');
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const base = process.argv[process.argv.indexOf('--station') + 1];
assert.match(base, /^http:\/\/127\.0\.0\.1:\d+$/);

async function verifier(nav, lg, largeur) {
  const p = await nav.newPage({ viewport: { width: largeur, height: 900 }, locale: lg, serviceWorkers: 'block' });
  p.setDefaultTimeout(5000);
  const erreurs = [], fr = lg === 'fr', maintenant = Date.UTC(2026, 0, 2, 12);
  const titre = fr ? 'Diagnostic assisté' : 'Assisted diagnostics';
  const niveaux = fr ? { minor: /mineur/i, major: /majeur/i, critical: /critique/i }
    : { minor: /minor/i, major: /major/i, critical: /critical/i };
  await p.clock.install({ time: new Date(maintenant) });
  await p.addInitScript(({ origine, langue }) => {
    if (location.origin === origine) localStorage.setItem('rtkc.lang', langue);
  }, { origine: base, langue: lg });
  p.on('pageerror', e => erreurs.push(e.message));
  p.on('console', m => { if (/content security policy/i.test(m.text())) erreurs.push(m.text()); });
  const api = { '/api/agents': { diagnoses: [], running: true }, '/api/login': { configured: true, logged_in: true } };
  let panne = false;
  await p.route('**/*', r => {
    const req = r.request(), url = new URL(req.url()), chemin = url.pathname;
    if (url.origin === base && req.method() === 'GET') {
      if (chemin.startsWith('/vigie/')) return r.continue();
      if (chemin.startsWith('/api/')) {
        if (panne && chemin === '/api/status') return r.fulfill({ status: 503, json: {} });
        return r.fulfill({ json: api[chemin] || {} });
      }
    }
    erreurs.push(req.method() + ' ' + chemin);
    return r.abort();
  });

  const entree = (antenna, jamming = 0) => ({ state: 'receiving', last_frame_ms: maintenant - 500,
    state_since_ms: maintenant - 300000, rx_health_ms: maintenant - 1000, antenna_seen_ok: true,
    rx_health: { antenna, jamming } });
  const sortie = { kind: 'ntrip', state: 'connected', bytes_sent: 1000 };
  function scenario(cas, checks = []) {
    const pipelines = cas.map(({ inputs, active = 0, outputs }, i) => ({
      id: 'rx' + i, active_input: active, inputs: inputs || [entree('ok')], outputs: outputs || [sortie]
    }));
    api['/api/status'] = { name: 'Essai', now_ms: maintenant, pipelines };
    api['/api/vigie'] = { max_receivers: 4, pipelines: cas.map(({ signal = 'stable', age = 1000, derived, active = 0 }, i) => ({
      id: pipelines[i].id, label: i ? 'Mat ' + i : 'Toit <b id="balise-indue">A</b>', derived: !!derived,
      signal_watch: { state: signal, at_ms: maintenant - age, input: active, samples: signal === 'learning' ? 3 : 72,
        cn0: signal === 'major' ? 27 : signal === 'minor' ? 34 : 40, reference: 40, threshold: 5 }
    })) };
    api['/api/diagnostics'] = { at_utc: new Date(maintenant).toISOString(), network: { checks } };
  }
  const accueil = base + '/vigie/accueil.html', cible = 'diagnostics.html#conseiller';
  const main = p.locator('[data-lang=' + lg + ']:visible main'), section = main.locator('#conseiller');
  const resume = main.locator('a[data-conseiller]');
  const cartes = (code, niveau) => section.locator('[data-conseil="' + code + '"]' + (niveau ? '[data-niveau="' + niveau + '"]' : ''));
  async function carte(code, niveau, texte) {
    const bloc = cartes(code, niveau);
    assert.equal(await bloc.count(), 1, code + ' · ' + niveau);
    assert.ok(await bloc.isVisible());
    const contenu = await bloc.innerText();
    if (niveaux[niveau]) assert.match(contenu, niveaux[niveau]);
    if (texte) assert.match(contenu, texte);
    return bloc;
  }
  async function verifierSection() {
    await main.locator('#conseiller:focus').waitFor();
    assert.ok(p.url().endsWith('/' + cible));
    assert.ok((await section.innerText()).includes(titre));
    assert.equal(await p.locator('#balise-indue').count(), 0, 'le libellé du récepteur reste du texte');
    assert.ok(await section.evaluate(s => s.scrollWidth <= s.clientWidth + 1 &&
      document.documentElement.scrollWidth <= innerWidth + 1), 'diagnostic lisible à ' + largeur + ' px');
  }
  scenario([{ signal: 'major' }, { signal: 'major', derived: true }, { signal: 'major', age: 3600000 }]);
  await p.goto(accueil);
  await main.waitFor();
  assert.equal(await resume.getAttribute('href'), cible);
  assert.equal(await p.locator('#balise-indue').count(), 0);
  await p.getByRole('button', { name: fr ? 'Fonctions' : 'Functions', exact: true }).click();
  await p.locator('dialog.index-fonctions a[href="' + cible + '"]').click();
  await verifierSection();
  const signal = await carte('signal', 'major', /dB/i);
  assert.ok(await signal.locator('a[href]').first().isVisible(), 'une piste pour vérifier la baisse du signal');
  assert.equal(await cartes('signal', 'minor').count(), 0);

  scenario([{ signal: 'minor' }]);
  await p.goto(accueil);
  assert.doesNotMatch(await main.innerText(), /Rien ne demande votre attention|Nothing needs your attention/);
  await resume.click();
  await verifierSection();
  await carte('signal', 'minor');

  scenario([{ signal: 'learning' }, { signal: 'major', derived: true }, { signal: 'major', age: 3600000 }]);
  await p.reload();
  await verifierSection();
  await carte('learning', 'info');
  assert.equal(await section.locator('[data-conseil=signal]:is([data-niveau=major],[data-niveau=minor])').count(), 0,
    'ni l’apprentissage, ni une chaîne dérivée, ni une mesure ancienne ne déclenchent une alerte de signal');

  scenario([
    { inputs: [entree('short', 2)], outputs: [{ ...sortie, state: 'auth_refused', name: 'ESSAI3', label: 'adresse-brute-interdite', last_error: 'texte-brut-interdit' }] },
    { inputs: [entree('no_current', 3)], outputs: [{ ...sortie, freshness: { late: true } }] },
    { inputs: [{ state: 'error' }], outputs: [{ ...sortie, state: 'waiting_data' }] }
  ], [{ key: 'interfaces', level: 'critical', title: 'interfaces' }]);
  await p.reload();
  await verifierSection();
  await carte('short', 'critical', /coaxial/);
  assert.doesNotMatch(await main.innerText(), /aucun problème détecté|no problem detected/i);
  await carte('no_current', 'critical', fr ? /alimentation/ : /antenna power/);
  await carte('jamming', 'minor');
  await carte('jamming', 'major');
  await carte('caster', 'major', fr ? /compte/ : /account/);
  await carte('late', 'minor', fr ? /débit/ : /traffic/);
  await carte('input', 'major', fr ? /liaison/ : /connection/);
  await carte('network', 'major', /Wi-Fi/i);
  assert.doesNotMatch(await section.innerText(), /texte-brut-interdit/);
  assert.match(await cartes('caster').innerText(), /ESSAI3 · R1/);
  assert.doesNotMatch(await cartes('caster').innerText(), /adresse-brute-interdite/);
  // Sortie série : même conseil quand le port ne suit pas, aucun quand le retard est fini.
  const serie = late => ({ kind: 'serial', state: 'writing', bytes_sent: 1000, freshness: { late, stale_frames: 12 } });
  scenario([{ outputs: [serie(true)] }, { outputs: [serie(false)] }]);
  await p.reload();
  await verifierSection();
  await carte('late', 'minor', fr ? /débit/ : /traffic/);

  scenario([{ inputs: [{ state: 'absent' }, { state: 'disabled' }], active: null },
    { inputs: [{ state: 'disabled' }], active: null }, { inputs: [entree('ok')] }]);
  await p.reload();
  await verifierSection();
  await carte('unplugged', 'info', fr ? /R1 .*débranché/ : /R1 .*unplugged/i);
  assert.equal(await cartes('input').count() + await cartes('silent').count(), 0, 'aucune panne inventée pour un port absent ou désactivé');

  const surcharge = entree('ok');
  surcharge.rx_health.cpu_overload = true;
  scenario([{ inputs: [surcharge] }, { inputs: [{ state: 'silent', last_frame_ms: maintenant - 45000 }] },
    { inputs: [{ state: 'error' }, entree('ok')], active: 1 }, { inputs: [entree('open')] }],
    [{ key: 'interfaces', level: 'critical' }]);
  api['/api/diagnostics'].at_utc = new Date(maintenant - 120000).toISOString();
  await p.reload();
  await verifierSection();
  await carte('overload', 'major');
  await carte('silent', 'major');
  await carte('open', 'critical');
  assert.equal(await cartes('network').count(), 0, 'un ancien diagnostic réseau ne décrit pas la situation actuelle');
  assert.equal(await cartes('input').count(), 0, 'secours en réception');
  assert.equal(await section.locator('[data-conseil]').first().getAttribute('data-niveau'), 'critical');

  // Une perte de trames peut laisser le port en réception sans entrée sélectionnée.
  const muette = { ...entree('short'), last_frame_ms: maintenant - 45000 };
  scenario([{ inputs: [muette], active: null, signal: 'major' }]);
  await p.reload();
  await verifierSection();
  await carte('silent', 'major');
  await carte('short', 'critical', fr ? /entrée unique/ : /single input/);
  assert.equal(await cartes('signal').count(), 0);
  scenario([{ inputs: [muette, entree('ok')], active: null, signal: 'major' }]);
  await p.reload();
  await verifierSection();
  assert.equal(await cartes('short').count() + await cartes('silent').count(), 0, 'aucune attribution au hasard à une entrée de secours');
  scenario([{ inputs: [muette], signal: 'major' }]);
  await p.reload();
  await verifierSection();
  await carte('silent', 'major');
  assert.equal(await cartes('signal').count(), 0, 'une réception ancienne ne valide pas le signal');

  scenario([{ outputs: [{ kind: 'ntrip', state: 'retry', sessions: 0 }] }]);
  await p.reload();
  await verifierSection();
  await carte('caster', 'minor');
  scenario([{ inputs: [muette, { state: 'error' }], outputs: [
    { kind: 'serial', state: 'retry' }, { kind: 'file', state: 'error' }, { kind: 'rinex', state: 'disabled' }
  ] }]);
  await p.reload();
  await verifierSection();
  await carte('serial', 'major', fr ? /série indisponible/ : /serial output unavailable/i);
  const stockage = await carte('recording', 'major', /RTCM/);
  assert.equal(await stockage.locator('a').getAttribute('href'), 'enregistrements.html');
  await carte('input', 'major');
  assert.equal(await cartes('silent').count(), 0, 'une seule panne pour une entrée muette et son secours en erreur');
  scenario([{ outputs: [{ kind: 'serial', state: 'writing' }, { kind: 'file', state: 'writing' }] }]);
  await p.reload();
  await verifierSection();
  assert.equal(await cartes('serial').count() + await cartes('recording').count() + await cartes('input').count(), 0,
    'les alertes disparaissent après reprise des entrées et sorties');
  scenario([{ signal: 'major' }, { inputs: [entree('short')], signal: 'major' }]);
  api['/api/status'].pipelines[0].complete = { from: ['rx1'], added: 2 };
  api['/api/vigie'].pipelines[1].neighbour = true;
  await p.reload();
  await verifierSection();
  await carte('signal', 'major', fr ? /plusieurs récepteurs/ : /multiple receivers/);
  assert.equal(await cartes('short').count(), 0, 'pas de conseil électrique local pour une base voisine');

  const sansHistorique = entree('no_current');
  delete sansHistorique.antenna_seen_ok;
  scenario([
    { inputs: [{ ...entree('no_current'), antenna_seen_ok: false }] },
    { inputs: [sansHistorique] },
    { inputs: [entree('short', 3), entree('ok')], active: 1 },
    { inputs: [entree('short')], derived: true }
  ]);
  await p.reload();
  await verifierSection();
  await carte('no_current', 'info', /passive/);
  await carte('no_current', 'unknown');
  assert.equal(await cartes('short').count() + await cartes('jamming').count(), 0,
    'entrée inactive et flux dérivé exclus du diagnostic électrique');

  scenario([{ signal: 'unknown', inputs: [{ ...entree('short', 3), rx_health_ms: maintenant - 120000 }] }]);
  await p.goto(accueil);
  await main.waitFor();
  assert.equal(await resume.count(), 0, 'aucun raccourci d’alerte pour des données inconnues seules');
  await p.goto(base + '/vigie/' + cible);
  await verifierSection();
  await carte('antenna', 'unknown');
  assert.equal(await cartes('short').count() + await cartes('jamming').count(), 0, 'état matériel périmé à 120 s');

  // Après un état normal, ne jamais présenter les anciennes mesures comme toujours valables.
  scenario([{}]);
  await p.reload();
  await verifierSection();
  await carte('antenna', 'info');
  panne = true;
  await p.clock.fastForward(11000);
  await main.locator('.stale').waitFor();
  await carte('offline', 'unknown');
  assert.doesNotMatch(await main.innerText(), /aucun problème détecté|no problem detected/i);
  assert.ok((await section.innerText()).includes(titre));
  assert.equal(await section.locator('[data-conseil]').count(), 1, 'aucun faux feu vert hors ligne');
  panne = false;
  await p.clock.fastForward(2500);
  await main.locator('.stale').waitFor({ state: 'detached' });
  await carte('antenna', 'info');
  assert.equal(await cartes('offline').count(), 0);
  assert.deepEqual(erreurs, []);
  await p.close();
  console.log('OK', lg, largeur, 'diagnostic assisté, lectures simulées uniquement');
}

(async () => {
  const nav = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  try {
    for (const lg of ['fr', 'en']) for (const largeur of [390, 1440]) await verifier(nav, lg, largeur);
  } finally { await nav.close(); }
})().catch(err => { console.error(err); process.exitCode = 1; });

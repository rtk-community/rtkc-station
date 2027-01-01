// SPDX-License-Identifier: AGPL-3.0-or-later
// Groupe « Réglages » de l'interface Vigie de la Station C (/vigie/reglages*.html), dans Chromium,
// contre la vraie Station C lancée ici sur 127.0.0.1 (dossier jetable, faux récepteurs RTCM de
// station-paquet/banc/faux_recepteur.c, boucle de relance sur le code de sortie 76 comme le service
// systemd), et un faux hub d'appairage HTTPS (AC jetable du banc, openssl) sur 127.0.0.1. Toute autre
// adresse est refusée. Politique de sécurité en mode bloquant : aucune violation ni erreur de script.
// Chaque page : français et anglais, ordinateur (1440 px) et téléphone (360 px) ; une seule Station,
// toutes les fonctions pour tous (décision du 16/12/2026) ; ce qui s'affiche vient de l'API de la même Station, ce qui s'enregistre est relu
// (station.toml par /api/settings, vigie.json par /api/vigie/settings).
// Usage : node scripts/test-station-vigie-reglages.cjs --station BIN --faux BIN --page NOM.html
'use strict';
// Playwright complet, ou « playwright-core » seul avec le Chrome de la machine (CSP_CHROME : CI).
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const assert = require('assert');
const crypto = require('crypto');
const fs = require('fs');
const https = require('https');
const net = require('net');
const os = require('os');
const path = require('path');
const { spawn, execFileSync } = require('child_process');

const PAGES = ['reglages.html', 'reglages-r2.html', 'reglages-r3.html', 'reglages-r4.html', 'reglages-station.html', 'reglages-avance.html',
  'reglages-donnees.html', 'reglages-appairage.html', 'reglages-etats-vides.html'];
function args() {
  const a = {};
  const v = process.argv.slice(2);
  for (let i = 0; i + 1 < v.length; i += 2) a[v[i].replace(/^--/, '')] = v[i + 1];
  if (!a.station || !a.faux || !PAGES.includes(a.page)) {
    console.error('usage : node scripts/test-station-vigie-reglages.cjs --station BIN --faux BIN --page ' + PAGES.join('|'));
    process.exit(2);
  }
  return a;
}
let n = 0;
function eq(obtenu, attendu, quoi) { n++; assert.deepStrictEqual(obtenu, attendu, quoi + ' : « ' + JSON.stringify(obtenu) + ' »'); console.log('ok    ' + quoi); }
function ok(cond, quoi) { n++; assert(cond, quoi); console.log('ok    ' + quoi); }
const dormir = (ms) => new Promise((r) => setTimeout(r, ms));
const portLibre = () => new Promise((r) => { const s = net.createServer(); s.listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => r(p)); }); });

// ---- Station d'essai : dossier jetable, faux récepteurs, relance sur 76.
class Station {
  constructor(bin, faux, { chaines = ['toit', 'mat'], mode = null, nom = 'rtkc-station', master = false } = {}) {
    this.bin = bin; this.faux = faux; this.chaines = chaines; this.mode = mode; this.nomProg = nom; this.master = master;
    this.dir = fs.mkdtempSync(path.join(os.tmpdir(), 'essai-vigie-reglages-'));
    this.procs = []; this.fin = false; this.cookie = '';
  }
  // Un port libre peut être pris par un autre essai lancé en même temps avant que la Station ne l'ouvre : c'est
  // alors la Station de l'autre essai qui répond. Dans ce cas seulement, on recommence avec un autre port.
  async lancer() {
    for (let reste = 3; ; reste--) {
      await this.preparer();
      if (await this.estLaNotre()) return;
      ok(reste > 1, 'port de la Station d\'essai libre');
      await this.eteindre();
    }
  }
  async portStation() { return portLibre(); }
  // La Station dit dans son propre journal si elle a ouvert son port, ou s'il était pris (« page fermée »).
  async estLaNotre() {
    for (let k = 0; k < 200; k++) {
      const journal = fs.readFileSync(path.join(this.dir, 'station.log'), 'utf8');
      if (journal.includes('page fermée sur')) return false;
      if (journal.includes('interface sur ' + this.url)) return true;
      await dormir(50);
    }
    throw new Error('la Station ne dit pas si sa page est ouverte');
  }
  async eteindre() {
    this.fin = true;
    const morts = [this.proc, ...this.procs].filter((p) => p && p.exitCode === null && p.signalCode === null).map((p) => new Promise((r) => { p.on('exit', r); p.kill('SIGKILL'); }));
    await Promise.all(morts);
    this.procs = []; this.fin = false;
    this.nettoyer(); fs.mkdirSync(this.dir, { mode: 0o700 });
  }
  async preparer() {
    this.port = await this.portStation();
    this.url = 'http://127.0.0.1:' + this.port;
    const toml = [];
    if (this.mode) toml.push(`mode = "${this.mode}"`);
    toml.push('[station]', 'name = "Essai Vigie"', '', '[api]', `listen = "127.0.0.1:${this.port}"`, '');
    let k = 0;
    for (const id of this.chaines) {
      const pr = await portLibre(), pc = await portLibre();
      this.procs.push(spawn(this.faux, ['rtcm', String(12471 + k++), String(pr)], { stdio: 'ignore' }));
      toml.push('[[pipeline]]', `id = "${id}"`, '[[pipeline.input]]', 'kind = "tcp"', `address = "127.0.0.1:${pr}"`, '[[pipeline.output]]', 'kind = "file"',
        `dir = "archives-${id}"`, '[[pipeline.output]]', 'kind = "ntrip_caster"', `listen = "127.0.0.1:${pc}"`, `mountpoint = "${id.toUpperCase()}"`, '');
    }
    fs.writeFileSync(path.join(this.dir, 'station.toml'), toml.join('\n'));
    if (this.master) {
      fs.mkdirSync(path.join(this.dir, 'mode-transition'), { mode: 0o700 });
      fs.writeFileSync(path.join(this.dir, 'mode-transition', 'legacy-edition'), 'master\n', { mode: 0o600 });
    }
    // Nom du programme (argv0) : une ancienne Master garde le nom rtkc-station-master.
    this.prog = path.join(this.dir, this.nomProg);
    fs.symlinkSync(path.resolve(this.bin), this.prog);
    this.demarrer();
    await this.attendre();
  }
  demarrer() {
    const p = spawn(this.prog, ['--config', path.join(this.dir, 'station.toml')], { cwd: this.dir, env: require('./vigie-environnement.cjs')(this.dir), stdio: ['ignore', 'ignore', fs.openSync(path.join(this.dir, 'station.log'), 'a')] });
    this.proc = p;
    p.on('exit', (code) => { if (!this.fin && code === 76) { (this.absences ??= []).push([Date.now(), Infinity]); this.demarrer(); } });
  }
  async attendre(ms = 30000) {
    const t0 = Date.now();
    for (;;) {
      try { const r = await fetch(this.url + '/api/status'); if (r.status === 200) { for (const a of this.absences || []) a[1] = Math.min(a[1], Date.now()); return; } } catch (e) { /* pas encore */ }
      if (Date.now() - t0 > ms) throw new Error('la Station ne répond pas : ' + fs.readFileSync(path.join(this.dir, 'station.log'), 'utf8').slice(-2000));
      await dormir(150);
    }
  }
  // Relance (code 76) après un changement enregistré : la Station s'arrête puis revient.
  async relance(pid0) {
    const t0 = Date.now();
    while (this.proc.pid === pid0 && Date.now() - t0 < 15000) await dormir(100);
    ok(this.proc.pid !== pid0, 'la Station a redémarré (code de sortie 76) après le changement');
    await this.attendre();
  }
  async http(methode, chemin, corps, { origine = true, session = true } = {}) {
    const h = {};
    if (corps !== undefined) h['content-type'] = 'application/json';
    if (origine) h.origin = origine === true ? this.url : origine;
    if (arguments[3] && arguments[3].site) h['sec-fetch-site'] = arguments[3].site;
    if (session && this.cookie) h.cookie = this.cookie;
    const r = await fetch(this.url + chemin, { method: methode, headers: h, body: corps === undefined ? undefined : JSON.stringify(corps) });
    const sc = r.headers.get('set-cookie');
    if (sc && session) this.cookie = sc.split(';')[0];
    const t = await r.text();
    let j = null;
    try { j = JSON.parse(t); } catch (e) { /* pas du JSON */ }
    return { s: r.status, j, t, h: r.headers };
  }
  lire(c) { return this.http('GET', c).then((r) => r.j); }
  async connexion() {
    await this.http('POST', '/api/login/setup', { password: 'essai-reglages-1' });
    const r = await this.http('POST', '/api/login', { password: 'essai-reglages-1' });
    ok(r.s === 200 && r.j.logged_in, 'connexion à la Station d\'essai (mot de passe choisi)');
  }
  arreter() {
    this.fin = true;
    for (const p of [this.proc, ...this.procs]) if (p && p.exitCode === null) try { p.kill('SIGTERM'); } catch (e) { /* déjà fini */ }
  }
  nettoyer() { fs.rmSync(this.dir, { recursive: true, force: true }); }
}

// ---- Faux hub d'appairage (HTTPS, AC jetable du banc) : réponses du protocole d'appairage.
const CROCKFORD = '0123456789ABCDEFGHJKMNPQRSTVWXYZ';
const HUB_NONCE = 'AAECAwQFBgcICQoLDA0ODw==';
function codeAppairage(fp, pub, sn, hn) {
  const h = crypto.createHash('sha256').update(`rtkc-pairing-v1\n${fp}\n${pub}\n${sn}\n${hn}`).digest();
  let bits = 0n;
  for (let i = 0; i < 5; i++) bits = (bits << 8n) | BigInt(h[i]);
  let c = '';
  for (let i = 7; i >= 0; i--) c += CROCKFORD[Number((bits >> BigInt(i * 5)) & 31n)];
  return c.slice(0, 4) + '-' + c.slice(4);
}
class FauxHub {
  constructor(dir, { ancien = false } = {}) {
    this.ancien = ancien;
    const run = (...a) => execFileSync('openssl', a, { stdio: 'ignore' });
    run('req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', `${dir}/ac.key`, '-out', `${dir}/ac.pem`, '-days', '2', '-subj', '/CN=AC du banc');
    run('req', '-newkey', 'rsa:2048', '-nodes', '-keyout', `${dir}/hub.key`, '-out', `${dir}/hub.csr`, '-subj', '/CN=127.0.0.1');
    fs.writeFileSync(`${dir}/ext.cnf`, 'subjectAltName=IP:127.0.0.1\nbasicConstraints=critical,CA:FALSE\n');
    run('x509', '-req', '-in', `${dir}/hub.csr`, '-CA', `${dir}/ac.pem`, '-CAkey', `${dir}/ac.key`, '-CAcreateserial', '-out', `${dir}/hub.pem`, '-days', '2', '-extfile', `${dir}/ext.cnf`);
    this.ca = fs.readFileSync(`${dir}/ac.pem`, 'utf8');
    const der = Buffer.from(this.ca.split('\n').filter((l) => l && !l.startsWith('-----')).join(''), 'base64');
    this.fp = crypto.createHash('sha256').update(der).digest('hex');
    this.empreinte = this.fp.match(/../g).join(':').toUpperCase();
    this.etat = 'pending'; this.motif = null; this.recu = []; this.n = 0;
    // La sortie NTRIP de test ne peut rencontrer aucun autre service local.
    this.caster = net.createServer(s => s.destroy());
    this.srv = https.createServer({ cert: fs.readFileSync(`${dir}/hub.pem`), key: fs.readFileSync(`${dir}/hub.key`) }, (q, r) => this.repondre(q, r));
  }
  async ecouter() {
    await new Promise(ok => this.caster.listen(0, '127.0.0.1', ok));
    await new Promise(ok => this.srv.listen(0, '127.0.0.1', ok));
    this.port = this.srv.address().port;
  }
  repondre(q, r) {
    let corps = '';
    q.on('data', (x) => { corps += x; });
    q.on('end', () => {
      const j = (code, v) => { r.writeHead(code, { 'content-type': 'application/json' }); r.end(JSON.stringify(v)); };
      const v = corps ? JSON.parse(corps) : null;
      this.recu.push([q.method, q.url, v]);
      if (q.url === '/.well-known/rtkc-hub') {
        // Un port interne différent ne doit jamais détourner l'adresse saisie.
        const port = this.ancien ? this.port : 1;
        return j(200, { service: 'rtkc-hub', name: 'Hub du banc', pairing_port: port, pairing_url: 'https://127.0.0.1:' + port });
      }
      if (q.url === '/api/v1/station-ca') return j(200, { ca_pem: this.ca });
      if (q.url === '/api/v1/pairing' && q.method === 'POST') {
        this.n++;
        // « pr1. » : version du protocole d'appairage.
        this.id = 'pr1.banc' + String(this.n).padStart(8, '0');
        this.pub = v.station_pub; this.commit = v.commit; this.demande = v;
        const date = s => new Date(Date.now() + s * 1000).toISOString().replace(/\.\d+Z$/, 'Z');
        return j(201, { id: this.id, ca_pem: this.ca, hub_nonce: HUB_NONCE, ca_fingerprint_sha256: this.empreinte,
          expires_at: date(this.ancien ? 600 : 7 * 86400), reveal_before: date(120), ...(this.ancien ? {} : { poll_s: 3 }) });
      }
      if (q.url === `/api/v1/pairing/${this.id}/reveal`) {
        this.code = codeAppairage(this.fp, this.pub, v.station_nonce, HUB_NONCE);
        return j(200, { code: this.autreDemande ? '0000-0000' : this.code, state: this.immediat ? 'accepted' : 'pending' });
      }
      if (q.url === `/api/v1/pairing/${this.id}` && q.method === 'GET') {
        const rep = { state: this.etat, code: this.code, decided_by: 'admin' };
        if (this.motif) rep.reason = this.motif;
        if (this.etat === 'accepted') {
          const ids = this.demande.pipelines || [this.demande.pipeline || 'toit'];
          const bases = ids.map((pipeline, i) => ({
            pipeline, mountpoint: this.ancien ? 'BANC0' : pipeline.toUpperCase() + (i === 0 ? '-2' : ''),
            token: 'st1.banc.' + i, source_user: 'src' + i, source_password: 'publication-du-banc-' + i
          }));
          rep.hub = { ca_pem: this.ca, update_signing_key: 'ed25519:' + 'A'.repeat(43) + '=', token: bases[0].token,
            mountpoint: bases[0].mountpoint, caster_port: this.caster.address().port, bases };
        }
        return j(200, rep);
      }
      if (q.url === `/api/v1/pairing/${this.id}/confirm`) return j(200, { state: 'done' });
      if (q.url === `/api/v1/pairing/${this.id}/withdraw`) return j(200, { state: 'cancelled' });
      return j(404, { code: 'not_found', error: 'x' });
    });
  }
  fermer() { this.srv.close(); this.caster.close(); }
}

// ---- Navigateur
async function navigateur() {
  return chromium.launch({ ...(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {}) });
}
async function ouvrir(nav, st, { largeur = 1440, langue = 'fr' } = {}) {
  const ctx = await nav.newContext({ viewport: { width: largeur, height: 900 }, locale: langue === 'fr' ? 'fr-FR' : 'en-GB', timezoneId: 'Europe/Paris', acceptDownloads: true });
  await ctx.route('**/*', (r) => (new URL(r.request().url()).hostname === '127.0.0.1' ? r.continue() : r.abort()));
  if (st.cookie) {
    const [nom, val] = st.cookie.split('=');
    await ctx.addCookies([{ name: nom, value: val, url: st.url }]);
  }
  const pr = await ctx.newPage();
  await require("./vigie-ouvrir.cjs")(pr);
  pr.fautes = [];
  // Page ouverte pendant un redémarrage voulu : ses appels refusés ne sont pas des fautes. Hors de ces
  // moments (une seconde de marge), un refus de connexion en reste une.
  pr.coupures = [];
  pr.sansReponse = () => pr.coupures.filter(([t]) => !(st.absences || []).some(([a, b]) => t >= a - 1000 && t <= b + 1000)).map(([, m]) => m);
  pr.on('console', (m) => {
    if (/net::ERR_(CONNECTION_(REFUSED|RESET)|EMPTY_RESPONSE)$/.test(m.text())) pr.coupures.push([Date.now(), m.text()]);
    else if (m.type() === 'error' || /Content Security Policy/i.test(m.text())) pr.fautes.push(m.text());
  });
  pr.on('pageerror', (e) => pr.fautes.push('erreur de script : ' + e.message));
  pr.reponses = [];
  pr.on('response', (r) => { if (r.status() >= 400) pr.reponses.push(r.status() + ' ' + r.request().method() + ' ' + new URL(r.url()).pathname); });
  pr.ctx = ctx;
  return pr;
}
async function aller(pr, st, page, langue = 'fr') {
  await pr.goto(st.url + '/vigie/' + page);
  const bloc = pr.locator(`[data-lang="${langue}"]`);
  if (langue !== 'fr') {
    // Anglais : menu « Affichage » du bloc français (le choix reste pour ce navigateur).
    const fr = pr.locator('[data-lang="fr"]');
    if (!(await bloc.locator('main h1').isVisible())) {
      await fr.locator('main h1').waitFor();
      await fr.locator('[data-act=menu]').first().click();
      await fr.locator('[data-act=en]').first().click();
    }
  }
  await bloc.locator('main h1').waitFor();
  await pr.waitForTimeout(300);
  return bloc;
}
async function sansFaute(pr, quoi) { await pr.waitForTimeout(200); eq([...pr.fautes, ...pr.sansReponse()], [], quoi + ' : aucune erreur de script ni violation de la politique de sécurité (réponses en erreur : ' + JSON.stringify(pr.reponses) + ')'); }

// ---- Essais communs : chaque page, deux langues, deux largeurs.
const TITRES = {
  'reglages.html': ['Réglages du récepteur 1', 'Receiver 1 settings'], 'reglages-r2.html': ['Réglages du récepteur 2', 'Receiver 2 settings'],
  'reglages-r3.html': ['Réglages du récepteur 3', 'Receiver 3 settings'], 'reglages-r4.html': ['Réglages du récepteur 4', 'Receiver 4 settings'],
  'reglages-station.html': ['Réglages de la station', 'Station settings'], 'reglages-avance.html': ['Réglages avancés', 'Advanced settings'],
  'reglages-donnees.html': ['Données', 'Data'], 'reglages-appairage.html': ['Appairage avec le hub', 'Pairing with the hub'],
  'reglages-etats-vides.html': ['Réglages : états sans donnée', 'Settings: states without data'],
};
async function affichage(nav, st, page) {
  for (const largeur of [1440, 360]) {
    for (const [i, langue] of ['fr', 'en'].entries()) {
      const pr = await ouvrir(nav, st, { largeur, langue });
      const b = await aller(pr, st, page, langue);
      eq((await b.locator('main h1').innerText()).trim(), TITRES[page][i], `${page} (${langue}, ${largeur} px) : titre`);
      const large = await pr.evaluate(() => document.documentElement.scrollWidth);
      ok(large <= largeur, `${page} (${langue}, ${largeur} px) : rien ne dépasse de l'écran (${large} px)`);
      // Données n'a plus de volet Message ajouté sous la page.
      eq((await b.locator('main').innerHTML()).includes('<!-- vigie:ajouts -->'), page !== 'reglages-donnees.html',
        page + ' (' + langue + ') : repère réservé aux parties ajoutées');
      // Interrupteurs au curseur de la maquette (pas de « main »).
      eq(await b.locator('[role=switch]').evaluateAll((l) => l.filter((e) => getComputedStyle(e).cursor === 'pointer').length), 0,
        `${page} (${langue}, ${largeur} px) : interrupteurs sans curseur « main », comme la maquette`);
      await sansFaute(pr, `${page} (${langue}, ${largeur} px)`);
      await pr.ctx.close();
    }
  }
}

// Écrit le champ (data-k) puis « change » : la page garde la saisie dans son brouillon.
async function saisir(b, sel, v) { const f = b.locator(sel).first(); await f.fill(String(v)); await f.dispatchEvent('change'); }
async function choisir(b, sel, v) { const f = b.locator(sel).first(); await f.selectOption(String(v)); }

// Suspend le prochain envoi dans le navigateur pour saisir pendant l'attente. La requête
// interceptée n'atteint pas la Station. Les autres écritures du banc restent réelles.
async function retenir(pr, chemin, clic) {
  let repondre;
  const attente = new Promise((resolve) => { repondre = resolve; });
  await pr.route(chemin, async (r) => { await r.fulfill(await attente); }, { times: 1 });
  await clic.click();
  return repondre;
}

async function brouillons(pr, b, k) {
  const titre = b.locator('main div.ph'), message = b.locator('main [role=status]:not(:empty)');
  const point = b.locator('[data-form="sortie"] [data-f="mountpoint"]');
  await b.locator('[data-edit]').first().click();
  await point.fill('ESSAI3');
  ok((await titre.innerText()).includes('Sortie non enregistrée'), 'Sortie : brouillon signalé dès la saisie');
  const sauver = b.locator('[data-ra="sortie"]');
  const refus = await retenir(pr, '**/api/settings/apply', sauver);
  ok((await message.innerText()).includes('Envoi'), 'Sortie : envoi en attente du serveur');
  refus({ status: 422, json: { error: 'refus du banc' } });
  await message.filter({ hasText: 'refus du banc' }).waitFor();
  eq(await point.inputValue(), 'ESSAI3', 'Sortie : saisie conservée en cas de refus');
  ok(!(await titre.innerText()).includes('Tout est enregistré'), 'Sortie : refus sans annonce de succès');
  pr.fautes = pr.fautes.filter((f) => !/status of 422/.test(f));
  const ambigu = await retenir(pr, '**/api/settings/apply', sauver);
  ambigu({ json: { applied: false } });
  await message.filter({ hasText: 'non confirmé' }).waitFor();
  eq(await point.inputValue(), 'ESSAI3', 'Sortie : réponse sans confirmation, saisie conservée');
  const ancien = await retenir(pr, '**/api/settings/apply', sauver);
  await point.fill('ESSAI4');
  ancien({ json: { applied: true, what: 'ancien montage' } });
  await message.filter({ hasText: 'Envoi' }).waitFor({ state: 'hidden' });
  eq(await point.inputValue(), 'ESSAI4', 'Sortie : la réponse précédente ne ferme pas la nouvelle saisie');
  ok((await titre.innerText()).includes('Sortie non enregistrée'), 'Sortie : nouveau brouillon toujours signalé');
  const dernier = await retenir(pr, '**/api/settings/apply', sauver);
  dernier({ json: { applied: true, what: 'nouveau montage' } });
  await message.filter({ hasText: 'Enregistré' }).waitFor();
  eq(await point.count(), 0, 'Sortie : fermeture après confirmation de la bonne saisie');

  const sid = b.locator(`[data-k="${k}station_id"]`);
  await saisir(b, `[data-k="${k}station_id"]`, '2420');
  const groupe = await retenir(pr, '**/api/vigie/settings/apply', b.locator('[data-ra="enregistrer"]'));
  await sid.fill('2421');
  groupe({ json: { applied: true, what: 'ancien identifiant' } });
  await message.filter({ hasText: 'Envoi' }).waitFor({ state: 'hidden' });
  eq(await sid.inputValue(), '2421', 'Réglages groupés : saisie pendant la requête conservée');
  ok((await titre.innerText()).includes('1 changement non enregistré'), 'Réglages groupés : nouvelle saisie non validée');
}

// ---- Page par page
// Sans sortie d'enregistrement, les propositions inchangées doivent pouvoir
// être préparées, annulées puis validées. Toutes les écritures restent dans Chromium.
async function premierEnregistrement(nav, st) {
  for (const [page, langue, largeur, rang] of [['reglages.html', 'fr', 390, 0], ['reglages-r2.html', 'en', 1440, 1]]) {
    const pr = await ouvrir(nav, st, { largeur, langue });
    const set = await st.lire('/api/settings'), envois = [];
    const q = set.pipelines.filter(x => !x.derived)[rang];
    q.station = { ...q.station, has_position: rang === 1 };
    q.outputs = q.outputs.filter(x => x.kind !== 'file' && x.kind !== 'rinex').map((x, index) => ({ ...x, index }));
    await pr.route('**/api/**', r => {
      const req = r.request(), chemin = new URL(req.url()).pathname;
      if (req.method() !== 'GET') {
        envois.push([req.method(), chemin, req.postDataJSON()]);
        if (chemin !== '/api/settings/apply') return r.fulfill({ status: 400, json: {} });
        const { change } = req.postDataJSON();
        q.outputs.push({ ...change, index: q.outputs.length });
        return r.fulfill({ json: { applied: true, what: 'RINEX' } });
      }
      return chemin === '/api/settings' ? r.fulfill({ json: set }) : r.fallback();
    });
    const b = await aller(pr, st, page, langue);
    const preparer = b.getByRole('button', { name: langue === 'fr' ? 'Préparer l’enregistrement' : 'Prepare recording' });
    const sauver = b.locator('[data-ra="enregistrer"]');
    eq(await preparer.count(), 1, page + ' : préparation explicite du premier enregistrement');
    ok(await pr.evaluate(() => document.documentElement.scrollWidth <= window.innerWidth), page + ' : aucun débordement');
    eq(await sauver.count(), 0, page + ' : les valeurs proposées ne sont pas un changement');
    await preparer.click();
    ok(await sauver.isEnabled(), page + ' : validation disponible sans toucher aux champs');
    await b.locator('[data-ra="annuler"]').click();
    eq(await sauver.count(), 0, page + ' : annulation du brouillon');
    await preparer.press('Enter');
    eq(envois, [], page + ' : préparation et annulation sans aucune écriture');
    await sauver.click();
    await b.getByText(langue === 'fr' ? 'fichiers RINEX' : 'RINEX files', { exact: true }).waitFor();
    eq(envois, [['POST', '/api/settings/apply', { change: {
      op: 'recording_set', pipeline: q.id, kind: 'rinex', version: rang ? '4.02' : '3.04', period: rang ? 'hourly' : 'daily',
      interval_s: rang ? 1 : 30, keep_days: 30, gzip: true, hatanaka: false, marker: null, dir: null, push: null
    } }]], page + ' : un seul ajout avec les valeurs proposées et le bon récepteur');
    eq(await preparer.count(), 0, page + ' : aucun ajout proposé pour un enregistrement existant');
    await sansFaute(pr, page + ' premier enregistrement');
    await pr.ctx.close();
  }
}

// Quatre montages sur la même destination. Aucun envoi de réglage hors du navigateur.
async function messagesRtcm(nav, st) {
  const pr = await ouvrir(nav, st, { largeur: 390 });
  const set = await st.lire('/api/settings');
  const sorties = [
    { keep_types: [], drop_types: [4090, 1005] },
    { keep_types: [1006], drop_types: [] },
    { keep_types: [1097, 1077, 4089, 1077], drop_types: [1020] },
    { keep_types: [1005, 1077], drop_types: [1005] }
  ].map((filtre, index) => ({ ...filtre, kind: 'ntrip', host: 'caster.invalid', port: 2101,
    mountpoint: 'ESSAI' + (index + 1), index, version: 2 }));
  Object.assign(sorties[2], { name: null, user: null, tls: false, antenna: 'declared' });
  set.pipelines[0].outputs = sorties;
  const envois = [];
  await pr.route('**/api/settings', r => r.fulfill({ json: set }));
  await pr.route('**/api/settings/apply', r => {
    envois.push(r.request().postDataJSON().change);
    return r.fulfill({ json: { applied: true } });
  });
  const b = await aller(pr, st, 'reglages.html#messages-2');
  const form = b.locator('[data-form="sortie"]');
  const caseDe = n => form.locator('[data-f="rtcm-' + n + '"]');
  const sauver = form.locator('[data-ra="sortie"]');
  const modifier = i => b.getByRole('button', { name: 'Modifier la sortie ESSAI' + (i + 1) + ' · R1', exact: true });
  const enregistrer = async i => {
    await sauver.click();
    await form.waitFor({ state: 'detached' });
    const ch = envois.at(-1);
    eq([ch.pipeline, ch.index], [set.pipelines[0].id, i], 'RTCM : seul le montage choisi est modifié');
    return [ch.keep_types, ch.drop_types];
  };
  eq(await form.count(), 1, 'RTCM : lien direct vers la sortie demandée');
  ok((await form.innerText()).includes('ESSAI3 · R1') && await modifier(2).isVisible(), 'RTCM : même nom dans la liste et le formulaire');
  ok(await form.locator('[data-messages]').evaluate(el => el.contains(document.activeElement) &&
    el.getBoundingClientRect().bottom > 0 && el.getBoundingClientRect().top < innerHeight), 'RTCM : zone des cases visible et focalisée');
  eq(await form.locator('[data-f="keep_types"],[data-f="drop_types"]').count(), 0, 'RTCM : aucune liste à saisir');
  ok(await caseDe(4089).isChecked() && !(await caseDe(1005).isChecked()), 'RTCM : type inconnu gardé et 1005 exclue');
  ok(await pr.evaluate(() => document.documentElement.scrollWidth <= innerWidth), 'RTCM : pas de débordement à 390 px');
  await sauver.click();
  await form.getByText("Rien à enregistrer : aucun changement, la station n'est pas redémarrée.").waitFor();
  eq(envois, [], 'RTCM : aucun envoi si les réglages de la destination sont inchangés');
  await form.locator('[data-f="name"]').fill('Essai');
  eq(await enregistrer(2), [sorties[2].keep_types, sorties[2].drop_types], 'RTCM : ordre et doublons inchangés si on renomme');
  ok((await b.locator('main .save [role=status]').innerText()).includes('ESSAI3 · R1'), 'RTCM : confirmation nommée');
  await modifier(2).click();
  await caseDe(1005).check();
  ok(!(await caseDe(1006).isChecked()) && await caseDe(4089).isChecked(), 'RTCM : aucune autre case ne change');
  const [garder, retirer] = await enregistrer(2);
  ok(garder.includes(1005) && garder.includes(4089) && retirer.includes(1020), 'RTCM : ajout isolé de 1005');
  await modifier(0).click();
  ok(await caseDe('autres').isChecked() && !(await caseDe(4090).isChecked()), 'RTCM : liste vide ouverte sauf exclusions');
  eq(await enregistrer(0), [[], [4090, 1005]], 'RTCM : conserver la liste vide et ses exclusions');
  await modifier(3).click();
  ok(!(await caseDe(1005).isChecked()), 'RTCM : exclusion prioritaire dans un ancien fichier');
  eq(await enregistrer(3), [[1005, 1077], [1005]], 'RTCM : conserver les deux listes historiques');
  await pr.goto(st.url + '/vigie/reglages.html#messages-1');
  await caseDe(1006).waitFor();
  ok(await caseDe(1006).isChecked() && !(await caseDe(1005).isChecked()), 'RTCM : 1006 seule après navigation par ancre');
  const nb = envois.length;
  await caseDe(1006).uncheck();
  await sauver.click();
  await form.getByRole('alert').waitFor();
  eq(envois.length, nb, 'RTCM : vider la sélection ne permet pas tout en silence');
  ok(!(await caseDe('autres').isChecked()), 'RTCM : aucune bascule automatique');
  await caseDe(1006).check();
  eq(await enregistrer(1), [[1006], []], 'RTCM : 1006 seule conservée');
  await modifier(1).click();
  await caseDe(1006).uncheck();
  await sauver.click();
  await form.locator('[data-ra="tous"]').click();
  await form.waitFor({ state: 'detached' });
  eq([envois.at(-1).keep_types, envois.at(-1).drop_types], [[], []], 'RTCM : liste ouverte sur confirmation explicite');
  await modifier(2).click();
  ok((await form.locator('[data-position-rtcm]').innerText()).includes('1005 exclue'), 'RTCM : le filtre explique la 1005 absente');
  await caseDe(1005).check();
  await form.locator('[data-numero]').fill('4072');
  await form.locator('[data-ra="type"]').click();
  ok(!(await caseDe(4072).isChecked()) && await caseDe(1005).isChecked(), 'RTCM : afficher un type conserve la sélection');
  await caseDe(4072).check();
  ok((await enregistrer(2))[0].includes(4072), 'RTCM : garder un autre type');
  await sansFaute(pr, 'Messages RTCM');
  await pr.ctx.close();
}

// Envoi d'une sortie : messages, cadence, rover de contrôle, description automatique du flux local.
// Enregistrement réel par l'API (relu dans station.toml), puis le formulaire sans envoi hors du navigateur.
async function reglagesEnvoi(nav, st) {
  const appliquer = async (change) => {
    const pid = st.proc.pid;
    const r = await st.http('POST', '/api/settings/apply', { change });
    if (r.s !== 202) console.error('change = ' + JSON.stringify(change));
    eq(r.s, 202, 'envoi : changement accepté (' + change.op + ') ' + (r.s === 202 ? '' : r.t));
    await st.relance(pid);
  };
  const chaine = async () => (await st.lire('/api/settings')).pipelines[0];
  const avant = (await chaine()).outputs.filter((o) => o.kind === 'ntrip_caster')[0];
  eq([avant.msm, avant.auto_description], [undefined, undefined], 'envoi : flux d’origine et description éteinte au départ');
  const ferme = await portLibre();
  const caster = { op: 'caster_set', pipeline: (await chaine()).id, host: '127.0.0.1', port: ferme, mountpoint: 'ENVOI', version: 2,
    password: 'essai-envoi-1', drop_types: [], keep_types: [] };
  await appliquer(caster);
  let o = (await chaine()).outputs.find((x) => x.mountpoint === 'ENVOI');
  eq([o.msm, o.rover_check], [undefined, undefined], 'envoi : rien de posé sans le demander');
  const change = { ...caster, index: o.index };
  delete change.password;
  await appliquer({ ...change, msm: 'msm4_1hz', rover_check: true });
  o = (await chaine()).outputs.find((x) => x.mountpoint === 'ENVOI');
  eq([o.msm, o.rover_check], ['msm4_1hz', true], 'envoi : messages, cadence et rover de contrôle enregistrés');
  await appliquer({ ...change, name: 'Essai' });
  o = (await chaine()).outputs.find((x) => x.mountpoint === 'ENVOI');
  eq([o.msm, o.rover_check, o.name], ['msm4_1hz', true, 'Essai'], 'envoi : un autre changement garde les choix');
  const refus = await st.http('POST', '/api/settings/apply', { change: { ...change, msm: 'msm5' } });
  eq(refus.s, 422, 'envoi : valeur inconnue refusée');
  await appliquer({ ...change, msm: 'original', rover_check: false });
  o = (await chaine()).outputs.find((x) => x.mountpoint === 'ENVOI');
  eq([o.msm, o.rover_check], [undefined, undefined], 'envoi : retour au flux d’origine, rover éteint');
  const local = (await chaine()).outputs.filter((x) => x.kind === 'ntrip_caster')[0];
  const loc = { op: 'local_set', pipeline: (await chaine()).id, index: local.index, kind: 'ntrip_caster', listen: local.listen,
    mountpoint: local.mountpoint, max_clients: local.max_clients };
  await appliquer({ ...loc, msm: 'msm4', auto_description: true });
  let l = (await chaine()).outputs.find((x) => x.index === local.index);
  eq([l.msm, l.auto_description], ['msm4', true], 'envoi : caster local, MSM4 et description automatique');
  await appliquer(loc);
  l = (await chaine()).outputs.find((x) => x.index === local.index);
  eq([l.msm, l.auto_description], ['msm4', true], 'envoi : caster local, un autre changement garde les choix');
  await appliquer({ ...loc, msm: 'original', auto_description: false });
  await appliquer({ op: 'caster_remove', pipeline: caster.pipeline, index: o.index });

  eq((await st.http('GET', '/api/vigie/profils')).s, 404, 'envoi : plus de page à part');
  eq((await st.http('GET', '/api/vigie/permanence')).s, 404, 'continuité : plus de page à part');
  const dispo = await st.lire('/api/flux/disponibilite?days=30');
  ok(dispo.chains.every((c) => c.continuity && Number.isInteger(c.continuity.observed_steps) && Number.isInteger(c.continuity.sent_steps)),
    'continuité : les relevés d’envoi sont lus avec la disponibilité');
  // Formulaire : textes des deux langues, deux largeurs, ce qui part à l'enregistrement.
  const textes = {
    fr: ['Messages envoyés', 'Flux d’origine', 'Cadence', 'Toutes les époques', 'Une par seconde au plus', 'Rover de contrôle', 'Description automatique du flux local', 'Modifier la sortie '],
    en: ['Messages sent', 'Original stream', 'Rate', 'Every epoch', 'At most one per second', 'Check rover', 'Automatic description of the local stream', 'Edit output ']
  };
  for (const [langue, largeur] of [['fr', 390], ['en', 1440], ['en', 390], ['fr', 1440]]) {
    const t = textes[langue], quoi = `envoi ${langue} ${largeur} px`;
    const pr = await ouvrir(nav, st, { largeur, langue });
    const set = await st.lire('/api/settings');
    set.pipelines[0].outputs = [
      { kind: 'ntrip', host: 'caster.invalid', port: 2101, mountpoint: 'ESSAI1', index: 0, version: 2, drop_types: [], keep_types: [] },
      { kind: 'ntrip_caster', listen: '127.0.0.1:1', mountpoint: 'LOCAL', index: 1, max_clients: 8 }];
    const envois = [];
    await pr.route('**/api/settings', (r) => r.fulfill({ json: set }));
    await pr.route('**/api/settings/apply', (r) => { envois.push(r.request().postDataJSON().change); return r.fulfill({ json: { applied: true } }); });
    let b = await aller(pr, st, 'reglages.html#sortie-0', langue);
    let form = b.locator('[data-form="sortie"]');
    const msm = () => form.getByLabel(t[0], { exact: true }), cad = () => form.getByLabel(t[2], { exact: true });
    eq([await msm().inputValue(), await cad().inputValue()], ['', ''], quoi + ' : valeurs d’origine');
    eq(await msm().locator('option').first().textContent(), t[1], quoi + ' : texte du flux d’origine');
    eq(await cad().locator('option').allTextContents(), [t[3], t[4]], quoi + ' : textes de la cadence');
    const rover = form.getByRole('switch', { name: t[5] });
    eq(await rover.getAttribute('aria-checked'), 'false', quoi + ' : rover de contrôle éteint');
    ok(await pr.evaluate(() => document.documentElement.scrollWidth <= innerWidth), quoi + ' : pas de débordement');
    // La case des messages MSM est un filtre : son nom la distingue du choix « Messages envoyés ».
    eq(await form.getByLabel('Observations (MSM4 / MSM7)', { exact: true }).count(), 1, quoi + ' : case des observations');
    await msm().selectOption('msm4');
    await cad().selectOption('1hz');
    await rover.focus();
    await pr.keyboard.press('Space');
    eq(await rover.getAttribute('aria-checked'), 'true', quoi + ' : rover allumé au clavier');
    await form.locator('[data-ra="sortie"]').click();
    await form.waitFor({ state: 'detached' });
    eq([envois.at(-1).msm, envois.at(-1).rover_check], ['msm4_1hz', true], quoi + ' : ce qui part (envoi NTRIP)');
    await pr.goto(st.url + '/vigie/reglages.html#sortie-1');
    form = b.locator('[data-form="sortie"]');
    const desc = form.getByRole('switch', { name: t[6] });
    await desc.waitFor();
    eq(await desc.getAttribute('aria-checked'), 'false', quoi + ' : description éteinte');
    eq(await form.getByRole('switch', { name: t[5] }).count(), 0, quoi + ' : pas de rover sur le caster local');
    await desc.click();
    await msm().selectOption('msm4');
    await form.locator('[data-ra="sortie"]').click();
    await form.waitFor({ state: 'detached' });
    eq([envois.at(-1).msm, envois.at(-1).auto_description], ['msm4', true], quoi + ' : ce qui part (caster local)');
    await sansFaute(pr, quoi);
    await pr.ctx.close();
  }
}

async function pageRecepteur(nav, st, page) {
  const set = await st.lire('/api/settings');
  const rang = page === 'reglages.html' ? 1 : Number(page.match(/r(\d)/)[1]);
  const pr = await ouvrir(nav, st);
  let b = await aller(pr, st, page);
  const q = set.pipelines.filter((x) => !x.derived)[rang - 1];
  if (!q) {
    const t = await b.locator('main').innerText();
    ok(/n'a pas de récepteur/.test(t), `${page} : pas de récepteur ${rang}, la page le dit`);
    await sansFaute(pr, page);
    return pr.ctx.close();
  }
  const k = q.id + ':';
  eq(await b.locator(`[data-k="${k}address"]`).inputValue(), q.inputs[0].address, `${page} : adresse TCP lue dans station.toml`);
  ok((await b.locator('main').innerText()).includes('relié en TCP'), `${page} : connexion « relié en TCP »`);
  // Choix « adresse TCP » dans la liste des ports pour une entrée TCP ;
  // explications de l'identifiant et de l'écart d'alerte dans la partie ajoutée, pas sous les champs.
  eq(await b.locator(`select[data-k="${k}device"] option[value=""]`).count(), 1, `${page} : entrée TCP, choix « adresse TCP » dans la liste des ports`);
  eq(await b.locator('main div.fd').filter({ hasText: /^(Identifiant du récepteur|Écart qui déclenche une alerte)/ }).locator('span.hint').count(), 0,
    `${page} : pas d'indice sous l'identifiant ni sous l'écart d'alerte (maquette)`);
  ok(/Identifiant du récepteur : nom de la chaîne/.test(await b.locator('main').innerText()) && /Écart d'alerte fixé par la station/.test(await b.locator('main').innerText()),
    `${page} : leurs explications sont dans la partie ajoutée`);
  // Identifiant RTCM refusé (5000) : champ en erreur, rien n'est envoyé.
  await saisir(b, `[data-k="${k}station_id"]`, '5000');
  ok(await b.locator(`[data-k="${k}station_id"][aria-invalid="true"]`).count() === 1, `${page} : identifiant RTCM 5000 refusé dans la page (0 à 4095)`);
  ok(await b.locator('main div.fd.bad.mod').count() === 1, `${page} : champ refusé dessiné comme la maquette (div.fd.bad.mod)`);
  // Valeurs justes : identifiant 2417, jours gardés 400, enregistrées puis relues.
  await saisir(b, `[data-k="${k}station_id"]`, '2417');
  await saisir(b, `[data-k="${k}keep_days"]`, '400');
  ok((await b.locator('main').innerText()).includes('2 changements'), `${page} : barre « 2 changements non enregistrés »`);
  // Saisie en cours, telle que la maquette reglages.html la dessine (le banc de comparaison ne rejoue
  // pas la saisie) : pastille orange en haut, champs modifiés, barre avec « Annuler » et « Enregistrer ».
  ok(/2 changements non enregistrés/.test(await b.locator('main div.ph').innerText()), `${page} : pastille « 2 changements non enregistrés » en haut de page`);
  eq(await b.locator('main div.fd.mod').count(), 2, `${page} : deux champs modifiés (div.fd.mod)`);
  eq(await b.locator('main div.save > button').count(), 2, `${page} : barre « Enregistrer » avec ses deux boutons`);
  const pid = st.proc.pid;
  await b.locator('[data-ra="enregistrer"]').first().click();
  await st.relance(pid);
  const set2 = await st.lire('/api/settings');
  const q2 = set2.pipelines.find((x) => x.id === q.id);
  eq(q2.station.station_id, 2417, `${page} : identifiant RTCM 2417 enregistré dans station.toml (relu)`);
  eq(q2.outputs.find((o) => o.kind === 'rinex' || o.kind === 'file' || o.kind === 'rtcm').keep_days, 400, `${page} : 400 jours gardés enregistrés (relu)`);
  ok(set2.journal[0].what.includes('2417'), `${page} : changement noté au journal des réglages`);
  b = await aller(pr, st, page);
  eq(await b.locator(`[data-k="${k}station_id"]`).inputValue(), '2417', `${page} : la page relue montre 2417`);
  // Sortie coupée puis rallumée (output_enable) : interrupteur de la ligne.
  const sw = b.locator('[data-sortie]').first();
  const avant = await sw.getAttribute('aria-checked');
  const aspect = () => sw.evaluate(el => {
    const actif = el.getAttribute('aria-checked') === 'true';
    const style = getComputedStyle(el);
    const couleur = style.getPropertyValue(actif ? '--ok' : '--line').trim();
    const rgb = couleur.slice(1).match(/../g).map(x => parseInt(x, 16)).join(', ');
    return style.backgroundColor === 'rgb(' + rgb + ')' &&
      (el.firstElementChild.getBoundingClientRect().left - el.getBoundingClientRect().left > 10) === actif;
  });
  ok(await aspect(), page + ' : couleur et position du curseur conformes à l’état initial');
  await sw.click();
  ok(await aspect(), page + ' : couleur et position du curseur suivent le changement');
  ok((await b.locator('main').innerText()).includes('1 changement'), `${page} : interrupteur de sortie (role=switch) → 1 changement`);
  await sw.press('Space');
  ok(!(await b.locator('main').innerText()).includes('1 changement'), `${page} : interrupteur au clavier (Espace) → plus de changement`);
  eq(await b.locator('[data-sortie]').first().getAttribute('aria-checked'), avant, `${page} : interrupteur revenu à son état`);
  if (rang === 1) await brouillons(pr, b, k);
  await positionConfirmee(pr, st, page, q.id);
  await sansFaute(pr, page);
  await pr.ctx.close();
}

// Position : première saisie, puis correction avec l'écart montré ; relue à l'API après chaque relance.
async function positionConfirmee(pr, st, page, id) {
  const lue = async () => { const p = (await st.lire('/api/position')).pipelines.find((x) => x.id === id); return [p.llh, p.frame, p.origin]; };
  const dlg = pr.locator('dialog.voile');
  for (const [lat, repere, attendu] of [['47,5', 'ITRF2020', /c'est la première/], ['47,50001', '', /Écart : 1,1118 m à l'horizontale, \+0,0000 m en hauteur/]]) {
    const b = await aller(pr, st, page), pid = st.proc.pid, avant = await lue();
    for (const [c, v] of [['lat', lat], ['lon', '-1,25'], ['h', '80,5'], ['frame', repere]]) await b.locator(`[data-form="position"] [data-f="${c}"]`).fill(v);
    const identifiant = b.locator('[data-form="position"] [data-f="station_id"]');
    if (await identifiant.count()) {
      const q = (await st.lire('/api/settings')).pipelines.find(x => x.id === id);
      eq(q.station.station_id, null, 'première position : identifiant exigé avant création de la table');
      await identifiant.fill('12');
    }
    await b.locator('[data-ra="position"]').click();
    await dlg.waitFor();
    ok(attendu.test(await dlg.innerText()), `${page} : confirmation de la position (${lat})`);
    eq(await lue(), avant, `${page} : rien d'enregistré avant le oui`);
    await dlg.locator('[data-oui]').click();
    await st.relance(pid);
    eq(await lue(), [[Number(lat.replace(',', '.')), -1.25, 80.5], repere || null, null], `${page} : position enregistrée (relue)`);
  }
}

// Vue locale sans session. Les deux canaux masqués et leurs envois restent
// dans le navigateur. Le banc reglages-demarrage.c vérifie la relecture du fichier.
async function canauxMasques(nav, st) {
  const local = { url: st.url };
  const pr = await ouvrir(nav, local);
  try {
    const set = (await st.http('GET', '/api/settings', undefined, { session: false })).j;
    const c = { telegram_chat_id_masked: true, telegram_token: true, email_user_masked: true, email_password: true,
      email_to: 'a@essai.invalid', email_from: 'de@essai.invalid', email_smtp: 'smtp://127.0.0.1:9', quiet_s: 300, resolved: true, min_level: 'warning' };
    set.notify = { channels: c };
    await pr.route('**/api/settings', r => r.fulfill({ json: set }));
    const envois = [];
    await pr.route('**/api/settings/apply', r => {
      const ch = r.request().postDataJSON().change;
      envois.push(ch);
      c.telegram_chat_id_masked = !!ch.keep_telegram_chat_id;
      c.email_user_masked = !!ch.keep_email_user;
      c.quiet_s = ch.quiet_s;
      return r.fulfill({ json: { applied: true, what: 'alertes' } });
    });
    const soumettre = async (nom, valeur, vider) => {
      const b = await aller(pr, local, 'reglages-station.html');
      const el = b.locator(nom);
      if (vider) eq(await el.inputValue(), '', 'Station : identifiant masqué sans session');
      await el.fill(valeur);
      if (vider) await el.fill('');
      const avant = envois.length;
      await b.locator('[data-ra="canaux"]').click();
      await b.locator('[data-message="canaux"]').filter({ hasText: /Enregistré|Rien|Aucun/ }).waitFor();
      eq(envois.length, avant + 1, 'Station : une modification envoyée depuis la vue locale');
      return envois[avant];
    };
    const delai = await soumettre('[data-k="n:quiet_s"]', '45', false);
    ok(delai.keep_telegram_chat_id && delai.keep_email_user, 'Station : champs masqués intacts après modification du délai');
    const tg = await soumettre('[data-form="canaux"] [data-f="telegram_chat_id"]', '123456', true);
    eq([tg.telegram_chat_id, tg.keep_telegram_chat_id, tg.keep_email_user], [null, undefined, true],
      'Station : retrait de Telegram seul sans session');
    const mail = await soumettre('[data-form="canaux"] [data-f="email_user"]', 'a@essai.invalid', true);
    eq([mail.email_user, mail.keep_email_user, mail.email_to], [null, undefined, c.email_to],
      'Station : retrait du compte SMTP seul sans session');
    // Adresses masquées dans les deux cartes : gardées telles quelles, ou retirées une à une.
    for (const k of ['email_to', 'email_from']) delete c[k];
    Object.assign(c, { ntfy_masked: true, webhook_masked: true, email_to_masked: true, email_from_masked: true, email_user_masked: true });
    const gardes = ch => ['ntfy', 'webhook', 'email_to', 'email_from', 'email_user'].filter(k => ch['keep_' + k]);
    const silence = await soumettre('[data-k="n:quiet_s"]', '50', false);
    eq([gardes(silence), silence.ntfy, silence.webhook, silence.email_to], [['ntfy', 'webhook', 'email_to', 'email_from', 'email_user'], null, null, null],
      'Station : adresses masquées gardées après modification du délai');
    const sujet = await soumettre('[data-k="n:ntfy"]', 'https://ntfy.invalid/x', true);
    eq([gardes(sujet), sujet.ntfy], [['webhook', 'email_to', 'email_from', 'email_user'], null], 'Station : retrait du sujet ntfy seul sans session');
    const crochet = await soumettre('[data-form="canaux"] [data-f="webhook"]', 'https://hook.invalid/x', false);
    eq([crochet.webhook, crochet.keep_webhook, crochet.keep_email_to], ['https://hook.invalid/x', undefined, true], 'Station : nouveau webhook saisi sans session');
    await sansFaute(pr, 'Alertes locales');
  } finally { await pr.ctx.close(); }
}

async function pageStation(nav, st) {
  await canauxMasques(nav, st);
  const pr = await ouvrir(nav, st);
  let b = await aller(pr, st, 'reglages-station.html');
  const set = await st.lire('/api/settings');
  eq(await b.locator('[data-k="s:name"]').inputValue(), set.station.name, 'Station : nom lu dans station.toml');
  let pid = st.proc.pid;
  await saisir(b, '[data-k="s:name"]', 'Ferme des Essais');
  await saisir(b, '[data-k="s:tagline"]', 'Titre d\'essai');
  // La relance vient 2 s après un envoi : rien au bout de 3 s, rien n'est parti.
  await pr.waitForTimeout(3000);
  eq([st.proc.pid, (await st.lire('/api/settings')).station.name], [pid, set.station.name], 'Station : quitter un champ n\'enregistre rien et ne redémarre pas la Station');
  await b.locator('[data-ra="identite"]').click();
  await st.relance(pid);
  eq((await st.lire('/api/settings')).station.name, 'Ferme des Essais', 'Station : nom enregistré dans station.toml (relu)');
  eq((await st.lire('/api/settings')).station.tagline, 'Titre d\'essai', 'Station : titre enregistré dans le même envoi (relu)');
  b = await aller(pr, st, 'reglages-station.html');
  pid = st.proc.pid;
  await saisir(b, '[data-k="s:name"]', 'Ferme des Essais 2');
  await b.locator('[data-ra="identite"]').click();
  await st.relance(pid);
  const apresNom = (await st.lire('/api/settings')).station;
  eq([apresNom.name, apresNom.tagline], ['Ferme des Essais 2', 'Titre d\'essai'], 'Station : nom seul changé, titre laissé en place (relus)');
  b = await aller(pr, st, 'reglages-station.html');
  pid = st.proc.pid;
  await saisir(b, '[data-k="s:tagline"]', '');
  await b.locator('[data-ra="identite"]').click();
  await st.relance(pid);
  eq((await st.lire('/api/settings')).station.tagline, set.station.tagline, 'Station : titre vidé, retour au texte par défaut (relu)');
  ok(!/^tagline/m.test(fs.readFileSync(path.join(st.dir, 'station.toml'), 'utf8')), 'Station : titre vidé, retiré de station.toml');
  b = await aller(pr, st, 'reglages-station.html');
  pid = st.proc.pid;
  await saisir(b, '[data-k="s:commune"]', 'Saint-Essai');
  await choisir(b, '[data-k="s:pays"]', 'France');
  await b.locator('[data-ra="identite"]').click();
  await pr.waitForTimeout(3000);
  eq(st.proc.pid, pid, 'Station : commune et pays sans redémarrage');
  const vs = await st.lire('/api/vigie/settings');
  eq([vs.commune, vs.pays], ['Saint-Essai', 'France'], 'Station : commune et pays enregistrés dans vigie.json (relus), sans redémarrage');
  // Mot de passe : l'actuel faux → refus dit dans la page ; le bon → changé, la session reste.
  // La carte est dans Système › Machine ; l'ancienne adresse y mène.
  eq(await b.locator('main input[type=password][data-f="current"]').count(), 0, 'Station : plus de mot de passe de la page dans Réglages › Station');
  await pr.goto('about:blank');
  await pr.goto(st.url + '/vigie/reglages-station.html#mot-de-passe');
  await pr.waitForURL('**/vigie/systeme.html#mots-de-passe');
  const carte = pr.locator('[data-lang="fr"]');
  const changer = async (actuel) => {
    await carte.locator('#mdp-actuel').fill(actuel);
    await carte.locator('#mdp-nouveau').fill('essai-reglages-2');
    await carte.locator('#mdp-encore').fill('essai-reglages-2');
    await carte.locator('.voile [data-ok]').click();
  };
  await carte.locator('#mdp-page').click();
  await changer('pas-le-bon');
  await carte.locator('#mdp-msg', { hasText: 'Mot de passe de la page faux.' }).waitFor();
  ok(true, 'Station : mot de passe actuel faux → refus écrit dans la page');
  // Ce refus (403) est voulu : le navigateur le note dans la console ; seul lui est retiré.
  eq(pr.reponses.filter((r) => r.startsWith('403 ')), ['403 POST /api/settings/apply'], 'Station : un seul refus 403, celui du mot de passe faux');
  pr.fautes = pr.fautes.filter((f) => !/status of 403 \(Forbidden\)/.test(f));
  pr.reponses = pr.reponses.filter((r) => !r.startsWith('403 '));
  await changer('essai-reglages-1');
  await carte.locator('#mdp-fait', { hasText: 'Mot de passe de la page web changé.' }).waitFor();
  const r = await fetch(st.url + '/api/login', { method: 'POST', headers: { 'content-type': 'application/json', origin: st.url }, body: JSON.stringify({ password: 'essai-reglages-2' }) });
  eq(r.status, 200, 'Station : nouveau mot de passe accepté par /api/login');
  st.cookie = r.headers.get('set-cookie').split(';')[0];
  // Alertes : ntfy vers 127.0.0.1 (rien ne sort), enregistrées dans station.toml.
  b = await aller(pr, st, 'reglages-station.html');
  pid = st.proc.pid;
  await saisir(b, '[data-k="n:ntfy"]', 'http://127.0.0.1:9/essai');
  await b.locator('[data-ra="alertes"]').click();
  await st.relance(pid);
  eq((await st.lire('/api/settings')).notify.channels.ntfy, 'http://127.0.0.1:9/essai', 'Station : sujet ntfy enregistré (relu)');
  // Le courriel demande un destinataire (carte « Alertes ») et un serveur (« Autres canaux ») : un seul envoi.
  b = await aller(pr, st, 'reglages-station.html');
  pid = st.proc.pid;
  await saisir(b, '[data-k="n:email_to"]', 'a@essai.invalid');
  await b.locator('[data-form="canaux"] [data-f="email_smtp"]').fill('smtp://127.0.0.1:9');
  await b.locator('[data-form="canaux"] [data-f="email_from"]').fill('de@essai.invalid');
  await b.locator('[data-ra="canaux"]').click();
  await st.relance(pid);
  const cn = (await st.lire('/api/settings')).notify.channels;
  eq([cn.ntfy, cn.email_to, cn.email_smtp, cn.email_from], ['http://127.0.0.1:9/essai', 'a@essai.invalid', 'smtp://127.0.0.1:9', 'de@essai.invalid'], 'Station : courriel réglé en un envoi depuis les deux cartes, ntfy gardé (relus)');
  pid = st.proc.pid;
  await st.http('POST', '/api/settings/apply', { change: { op: 'notify_remove' } });
  await st.relance(pid);
  await sansFaute(pr, 'reglages-station.html');
  await pr.ctx.close();
}

// Réponses retenues dans Chromium. Aucune écriture de ces réglages sur la Station.
async function brouillonDonnees(pr, st, initial) {
  const valeurs = { ...initial, duree_jours: 90, journal_acces: false };
  const envois = [];
  let repondre, lectures = 0;
  const attente = new Promise((resolve) => { repondre = resolve; });
  await pr.route('**/api/vigie/settings', async r => {
    if (r.request().method() === 'POST') {
      const corps = r.request().postDataJSON();
      envois.push(corps);
      if (envois.length === 1) await attente;
      Object.assign(valeurs, corps);
    } else { lectures++; }
    return r.fulfill({ json: valeurs });
  });
  const b = await aller(pr, st, 'reglages-donnees.html');
  const duree = b.locator('[data-k="d:duree_jours"]'), journal = b.locator('[data-sw="journal_acces"]');
  const sauver = b.locator('[data-ra="enregistrer"]'), message = b.locator('main [role=status]').first();
  await saisir(b, '[data-k="d:duree_jours"]', '45');
  await journal.click();
  await sauver.click();
  await message.filter({ hasText: 'Envoi' }).waitFor();
  // Revenir au choix initial et taper une autre durée sans quitter le champ.
  await journal.click();
  await duree.fill('37');
  const bloque = await sauver.isDisabled();
  repondre();
  await message.filter({ hasText: 'Envoi' }).waitFor({ state: 'hidden' });
  eq(envois, [{ duree_jours: 45, journal_acces: true }], 'Données : seule la première saisie est partie');
  eq(await duree.inputValue(), '37', 'Données : la réponse précédente conserve la durée en cours de saisie');
  eq(await journal.getAttribute('aria-checked'), 'false', 'Données : retour au choix initial conservé');
  ok(bloque, 'Données : second envoi bloqué pendant le premier');
  ok(await duree.evaluate(champ => champ === document.activeElement), 'Données : la durée conserve le focus');
  ok((await message.innerText()).includes('restent à enregistrer'), 'Données : aucune annonce de succès pour la nouvelle saisie');
  const compteur = b.locator('main .save > div > span');
  eq(await compteur.innerText(), '2 changements à enregistrer.', 'Données : les deux saisies restent à enregistrer après relecture');
  await sauver.click();
  await message.filter({ hasText: 'Enregistré.' }).waitFor();
  eq(envois[1], { duree_jours: 37, journal_acces: false }, 'Données : la seconde validation transmet les deux changements');
  eq(await compteur.innerText(), 'Aucun changement.', 'Données : compteur à zéro après confirmation des deux changements');
  eq(lectures, 1, 'Données : le POST rend les réglages relus sans nouvelle requête de lecture');
  await saisir(b, '[data-k="d:duree_jours"]', '30');
  const incomplet = await retenir(pr, '**/api/vigie/settings', sauver);
  incomplet({ json: {} });
  await message.filter({ hasText: 'non confirmé' }).waitFor();
  eq(await duree.inputValue(), '30', 'Données : durée conservée après réponse 200 sans confirmation');
  eq(await compteur.innerText(), '1 changement à enregistrer.', 'Données : une réponse vide ne valide pas le brouillon');
  ok(await sauver.isEnabled(), 'Données : nouvel envoi possible après une réponse incomplète');
}

async function pageDonnees(nav, st) {
  const pr = await ouvrir(nav, st);
  const b = await aller(pr, st, 'reglages-donnees.html');
  const v0 = await st.lire('/api/vigie/settings');
  eq(await b.locator('[data-k="d:duree_jours"]').inputValue(), String(v0.duree_jours), 'Données : durée lue dans vigie.json');
  await saisir(b, '[data-k="d:duree_jours"]', '400');
  ok(/182/.test(await b.locator('main').innerText()) && await b.locator('div.fd.bad').count() >= 1, 'Données : 400 jours refusés (182 au plus), panneau « Valeur refusée »');
  await saisir(b, '[data-k="d:duree_jours"]', '90');
  await b.locator('[role=switch]').nth(1).click();
  await b.locator('[data-ra="enregistrer"]').click();
  await pr.waitForTimeout(1000);
  const v1 = await st.lire('/api/vigie/settings');
  eq([v1.duree_jours, v1.journal_acces], [90, !v0.journal_acces], 'Données : durée 90 jours et journal des accès enregistrés (relus)');
  const r = await st.http('POST', '/api/vigie/settings', { duree_jours: 400 });
  eq(r.s, 422, 'Données : la Station refuse aussi 400 jours (422)');
  await st.http('POST', '/api/vigie/settings', { duree_jours: v0.duree_jours, journal_acces: v0.journal_acces });
  await brouillonDonnees(pr, st, v0);
  await sansFaute(pr, 'reglages-donnees.html');
  await pr.ctx.close();
}

async function pageAvance(nav, st, a) {
  const pr = await ouvrir(nav, st);
  let b = await aller(pr, st, 'reglages-avance.html');
  // Plus de mode simple ni pro (décision du 16/12/2026) : ni interrupteur « Mode pro », ni choix du mode ;
  // les trois fonctions (contrôle croisé, entrée de secours, secours et complément) sont offertes.
  eq(await b.locator('[data-ra="pro"], [data-form="mode"], [data-ra="mode"]').count(), 0, 'Avancé : ni interrupteur « Mode pro » ni choix du mode');
  eq(await b.locator('[role="switch"][data-ra]').count(), 3, 'Avancé : trois fonctions (contrôle croisé, secours, complément)');
  eq(await b.locator('[role="switch"][data-ra="secours"]').getAttribute('aria-disabled'), null, 'Avancé : entrée de secours réglable');
  ok(!/mode pro|mode simple/i.test(await b.locator('main').innerText()), 'Avancé : la page ne parle plus de mode simple ni pro');
  // Réglages en fichier : partis dans Système › Sauvegardes ; ici, ni bouton ni champ, anciennes routes retirées.
  eq(await b.locator('[data-ra="exporter"], [data-ra="importer"], [data-fichier], input[type=file]').count(), 0, 'Avancé : plus de réglages en fichier');
  ok(await b.locator('[data-ra="zero"]').isVisible(), 'Avancé : la remise à zéro reste');
  eq([(await st.http('GET', '/api/vigie/settings/export')).s, (await st.http('POST', '/api/vigie/settings/import', { format: 'x' })).s], [404, 404], 'Avancé : anciennes routes export et import → 404');
  // Les mêmes garanties sur les nouvelles routes : sans mot de passe sur demande, aller-retour, ancien format
  // accepté, format inconnu refusé, autre site et absence de session refusés.
  const route = '/api/vigie/restauration', b64 = (x) => Buffer.from(JSON.stringify(x)).toString('base64');
  const [tel] = await (async () => { const p = await aller(pr, st, 'systeme-sauvegardes.html'); await p.locator('#avecMdp').click(); return Promise.all([pr.waitForEvent('download'), p.locator('#garderFichier').click()]); })();
  const fichier = path.join(st.dir, 'export.json');
  await tel.saveAs(fichier);
  const ex = JSON.parse(fs.readFileSync(fichier, 'utf8'));
  eq(ex.format, 'rtkc-station-reglages', 'Sauvegardes : export, format « rtkc-station-reglages »');
  ok(!/essai-reglages|password\s*=\s*"[^"]/.test(JSON.stringify(ex)), 'Sauvegardes : export sans mot de passe');
  const appliquer = async (x, o) => {
    const a = await st.http('POST', route + '/apercu', { file_b64: b64(x) }, o);
    if (a.s !== 200) return a;
    const c = { ports: {}, secrets: {}, casters: {} };
    for (const y of a.j.a_completer) if (y.code === 'port') c.ports[y.id] = '';
    if (a.j.envoi !== 'aucun') c.envoyer = a.j.envoi === 'choix';
    return st.http('POST', route + '/appliquer', { file_b64: b64(x), apercu: a.j.apercu, choix: c }, o);
  };
  let pid = st.proc.pid;
  await st.http('POST', '/api/settings/apply', { change: { op: 'station_name', name: 'Nom à remplacer', tagline: null } });
  await st.relance(pid);
  pid = st.proc.pid;
  const remis = await appliquer(ex);
  ok(remis.s >= 200 && remis.s < 300, 'Sauvegardes : fichier sans mots de passe restauré (' + remis.s + ')');
  await st.relance(pid);
  const nomFichier = (ex.station_toml.match(/^name = "([^"]*)"/m) || [])[1];
  eq((await st.lire('/api/settings')).station.name, nomFichier, 'Sauvegardes : le nom du fichier (« ' + nomFichier + ' ») remplace « Nom à remplacer » (relu)');
  // Version 1 (fichier d'avant, sans mots de passe) : toujours acceptée ; format inconnu : refusé.
  eq((await appliquer({ ...ex, format: 'autre-format' })).s, 422, 'Sauvegardes : format inconnu → 422');
  const { secrets, ...v1 } = ex;
  pid = st.proc.pid;
  const ancien = await appliquer({ ...v1, version: 1 });
  ok(ancien.s >= 200 && ancien.s < 300, 'Sauvegardes : fichier de version 1 accepté (' + ancien.s + ')');
  await st.relance(pid);
  eq((await st.http('POST', '/api/login/local', { required: true })).s, 200, 'Sauvegardes : mot de passe exigé aussi en local');
  // CSRF et session. Garde existante de la Station (st_origin_allowed) : Origin d'un autre site, ou requête
  // marquée « cross-site » par le navigateur, refusée ; sans Origin ni Sec-Fetch-Site (client hors navigateur)
  // la session reste exigée.
  for (const [c, corps] of [['/export', { passwords: true }], ['/apercu', { file_b64: b64(ex) }], ['/appliquer', { file_b64: b64(ex), apercu: 'x', choix: {} }]]) {
    eq((await st.http('POST', route + c, corps, { origine: 'http://127.0.0.2:8123' })).s, 403, 'Sauvegardes : ' + c + ' depuis un autre site (Origin) → 403');
    eq((await st.http('POST', route + c, corps, { origine: false, session: false })).s, 401, 'Sauvegardes : ' + c + ' sans session (client hors navigateur) → 401');
  }
  eq((await st.http('POST', '/api/vigie/reset', { confirm: true }, { origine: false, site: 'cross-site' })).s, 403, 'Avancé : remise à zéro « cross-site » → 403');
  eq((await st.http('POST', '/api/vigie/reset', { confirm: true }, { session: false })).s, 401, 'Avancé : remise à zéro sans session → 401');
  eq((await st.http('POST', '/api/vigie/settings/apply', { changes: [] }, { origine: 'http://127.0.0.2:8123' })).s, 403, 'Avancé : changements groupés depuis un autre site → 403');
  // Remise à zéro (Station d'essai locale seulement) : deux clics, réglages d'usine relus.
  await pr.waitForTimeout(2600);
  b = await aller(pr, st, 'reglages-avance.html');
  await b.locator('[data-ra="zero"]').click();
  ok(/Confirmer|confirmer/.test(await b.locator('[data-ra="zero"]').innerText()), 'Avancé : remise à zéro, premier clic → demande de confirmation');
  pid = st.proc.pid;
  await b.locator('[data-ra="zero"]').click();
  await st.relance(pid);
  // Réglages d'usine : nom « Ma base », premier récepteur seul ; mot de passe effacé (nouvelle connexion).
  const lg = await (await fetch(st.url + '/api/login')).json();
  eq(lg.configured, false, 'Avancé : remise à zéro → mot de passe de la page effacé');
  await st.connexion();
  const s3 = await st.lire('/api/settings');
  eq([s3.station.name, s3.pipelines.length], ['Ma base', 1], 'Avancé : remise à zéro → réglages d\'usine (« Ma base », premier récepteur seul), relus');
  await sansFaute(pr, 'reglages-avance.html');
  await pr.ctx.close();
}

// Parcours du Hub actuel, avant les contrôles de compatibilité avec l’ancien.
async function accordImmediat(nav, a) {
  const st = new Station(a.station, a.faux, { chaines: ['toit'] });
  const hub = new FauxHub(st.dir);
  hub.immediat = true;
  hub.etat = 'accepted';
  await hub.ecouter();
  try {
    await st.lancer();
    await st.connexion();
    const pr = await ouvrir(nav, st);
    const b = await aller(pr, st, 'reglages-appairage.html');
    const pid = st.proc.pid;
    await saisir(b, '[data-k="ap:host"]', '127.0.0.1:' + hub.port);
    await b.locator('[data-ra="relier"]').click();
    await st.relance(pid);
    await b.getByText('Reliée.', { exact: true }).waitFor({ timeout: 8000 });
    await b.getByText("Le nom TOIT était pris : votre base s'appelle TOIT-2.", { exact: true }).waitFor({ timeout: 8000 });
    eq(hub.recu.filter(x => x[0] === 'GET' && x[1].endsWith(hub.id)).length, 1, 'Accord à la révélation suivi de la lecture signée');
    eq(hub.recu.filter(x => x[1].endsWith('/confirm')).length, 1, 'Accord immédiat confirmé sans recharger la page');
    await sansFaute(pr, 'Appairage immédiat');
    await pr.ctx.close();
  } finally { hub.fermer(); st.arreter(); st.nettoyer(); }
}

async function pageLiaison(nav, a, chaines) {
  const st = new Station(a.station, a.faux, { chaines });
  const hub = new FauxHub(st.dir);
  await hub.ecouter();
  try {
    await st.lancer();
    await st.connexion();
    const pr = await ouvrir(nav, st, { largeur: 390 });
    const commencees = [];
    pr.on('request', r => { if (new URL(r.url()).pathname.startsWith('/api/pairing/')) commencees.push(new URL(r.url()).pathname); });
    let b = await aller(pr, st, 'reglages-appairage.html');
    const page = b.locator('main');
    const adresse = '127.0.0.1:' + hub.port;
    const url = 'https://' + adresse;
    eq(await page.locator('input:not([type=checkbox]), select, textarea').count(), 1, 'Une seule case à remplir');
    eq(await page.locator('[data-k="ap:port"], [data-ra="chercher"]').count(), 0, 'Ni port séparé ni recherche locale');
    eq((await page.locator('[data-ra="relier"]').innerText()).trim(), 'Relier', 'Bouton Relier');
    eq(commencees, [], 'Aucune démarche avant le clic');
    const sansCode = async () => {
      const t = await page.innerText();
      ok(!/code|mot de passe|tunnel|WireGuard|10 min|expire dans|réseau local/i.test(t), 'Aucun code, mot de passe, compte à rebours ou recherche sur le réseau');
      if (hub.code) ok(!(await page.innerHTML()).includes(hub.code), 'Aucun code du hub actuel dans le balisage');
      eq(await page.locator('[aria-label^="Code à comparer"]').count(), 0, 'Pas de code à lire');
      ok(await pr.evaluate(() => document.documentElement.scrollWidth <= innerWidth), 'Aucun débordement à 390 px');
    };
    await sansCode();
    await saisir(b, '[data-k="ap:host"]', adresse);
    eq(await page.locator('[data-avec]').count(), chaines.length - 1, 'Choix des autres récepteurs disponibles');
    for (const id of chaines.slice(1)) await page.locator('[data-avec="' + id + '"]').check();
    const rep = pr.waitForResponse(r => r.url().endsWith('/api/pairing/start'));
    await page.locator('[data-ra="relier"]').click();
    const r = await rep;
    eq(r.request().postDataJSON(), { url, pipeline: chaines[0], pipelines: chaines, replace: false }, 'Adresse complète et seuls récepteurs choisis');
    ok(r.ok(), 'Démarche acceptée par la Station');
    const attente = 'Demande reçue, en attente. Vous pouvez fermer cette page.';
    await page.getByText(attente, { exact: true }).waitFor({ timeout: 15000 });
    ok(hub.code && hub.demande.wait === true, 'Révélation reçue, attente prolongée demandée');
    eq(hub.demande.pipelines, chaines, 'Liste ordonnée même avec un seul récepteur');
    eq(hub.demande.mountpoints, chaines.map(id => id.toUpperCase()), 'Un nom proposé par récepteur');
    await sansCode();
    ok((await page.innerText()).includes("Identité du hub non vérifiée : c'est une première connexion. Elle est maintenant mémorisée."), 'Premier contact par adresse IP signalé');
    b = await aller(pr, st, 'reglages-appairage.html');
    await b.getByText(attente, { exact: true }).waitFor();
    eq(hub.n, 1, 'Rouvrir la page reprend la démarche en cours');
    eq(commencees.filter(x => x.endsWith('/discover')).length, 0, 'Aucune recherche locale');
    const pid = st.proc.pid;
    hub.etat = 'accepted';
    await st.relance(pid);
    eq(hub.recu.filter(x => x[1].endsWith('/confirm')).length, 1, 'Une confirmation pour tous les récepteurs');
    const rg = await st.lire('/api/vigie/reglages'), set = await st.lire('/api/settings');
    eq(rg.pairing.hubs.length, chaines.length, 'Nombre de liaisons enregistrées');
    for (const [k, id] of chaines.entries()) {
      const l = rg.pairing.hubs.find(x => x.pipeline === id);
      eq(l.url, url, 'L’adresse et le port n’ont pas changé');
      eq(l.ca_sha256, hub.empreinte, 'Autorité mémorisée');
      eq(l.verified, false, 'Une IP ne donne pas une identité vérifiée');
      const q = set.pipelines.find(x => x.id === id);
      ok(q.hub_link && q.outputs.some(x => x.kind === 'ntrip' && x.mountpoint === (k ? 'MAT' : 'TOIT-2') &&
        x.host === '127.0.0.1' && x.port === hub.caster.address().port), 'Sortie du hub enregistrée avec le nom attribué');
    }
    await aller(pr, st, 'reglages-appairage.html');
    await page.getByText('Reliée.', { exact: true }).waitFor();
    ok((await page.innerText()).includes("Le nom TOIT était pris : votre base s'appelle TOIT-2."), 'Le changement de nom reste visible après redémarrage');
    await sansCode();
    const refus = new Promise(resolve => pr.once('dialog', async d => { const texte = d.message(); await d.dismiss(); resolve(texte); }));
    await page.locator('[data-ra="refaire"]').click();
    ok((await refus).includes(adresse), 'Réappairage de la même base soumis à confirmation');
    eq(commencees.filter(x => x.endsWith('/start')).length, 1, 'Refuser le remplacement ne déclenche aucune autre demande');
    await sansFaute(pr, 'Appairage sans code');
    await pr.ctx.close();
  } finally { hub.fermer(); st.arreter(); st.nettoyer(); }
}

async function pageAppairage(nav, st) {
  const hub = new FauxHub(st.dir, { ancien: true });
  await hub.ecouter();
  const pr = await ouvrir(nav, st);
  let b = await aller(pr, st, 'reglages-appairage.html');
  ok((await b.locator('main').innerText()).includes('pas encore relié'), 'Appairage : état « pas encore relié » (aucune liaison dans station.toml)');
  ok((await b.locator('main').innerText()).includes('Aucune demande envoyée'), 'Appairage : aucune demande au départ');
  ok(!(await b.locator('main ol').innerText()).includes('Demande envoyée'), 'Appairage : la première étape est encore à venir');
  eq(await b.locator('main [role=img][aria-label*="position approchée"]').count(), 0, 'Appairage : aucun faux interrupteur de position');
  await saisir(b, '[data-k="ap:host"]', '127.0.0.1:' + hub.port);
  eq(await b.locator('[data-k="ap:port"]').count(), 0, 'Ancien hub : adresse et port dans le même champ');
  const refus = await retenir(pr, '**/api/pairing/start', b.locator('[data-ra="relier"]'));
  ok((await b.locator('main').innerText()).includes('Envoi de la demande'), 'Appairage : réponse en attente');
  refus({ status: 422, json: { error: 'refus du banc' } });
  await b.getByText('refus du banc', { exact: false }).first().waitFor();
  ok((await b.locator('main').innerText()).includes('Aucune demande envoyée'), 'Appairage : la tentative refusée ne compte pas comme un envoi');
  pr.fautes = pr.fautes.filter((f) => !/status of 422/.test(f));
  await b.locator('[data-ra="relier"]').click();
  await b.locator('[aria-label^="Code à comparer"]').first().waitFor({ timeout: 15000 }).catch(async (e) => {
    console.error('page : ' + (await b.locator('main [role=status]').first().innerText()) + ' ; réponses ' + JSON.stringify(pr.reponses) + ' ; hub ' + JSON.stringify(hub.recu).slice(0, 600));
    throw e;
  });
  const affiche = (await b.locator('[aria-label^="Code à comparer"] span:not([aria-hidden])').allInnerTexts()).join('-');
  eq(affiche, hub.code, 'Appairage : le code affiché est celui que calcule le hub (comparaison des deux écrans)');
  ok((await b.locator('main').innerText()).includes('En attente de l\'administrateur'), 'Appairage : demande en attente');
  ok(hub.demande && typeof hub.demande === 'object', 'Appairage : demande reçue par le hub');
  ok((await b.locator('main ol').innerText()).includes('Demande envoyée'), 'Appairage : envoi confirmé après réception par le faux hub');
  await pr.route('**/api/pairing/poll', (x) => x.fulfill({ json: { state: 'expired', code: hub.code } }), { times: 1 });
  b = await aller(pr, st, 'reglages-appairage.html');
  ok((await b.locator('main div.ph').innerText()).includes('Demande expirée'), 'Appairage : expiration signalée');
  b = await aller(pr, st, 'reglages-appairage.html');
  // Refus avec motif → page « refusée » avec le motif du hub.
  // Motif long → la pastille dit « Refusée » seule (elle ne passe pas
  // à la ligne et débordait à 360 px), le motif entier est dans la carte.
  const motif = 'Le nom QVNE est déjà pris par une base de Nantes. Proposez QVNB, merci.';
  hub.etat = 'refused'; hub.motif = motif;
  await b.getByText(`Motif : « ${motif} »`).waitFor({ timeout: 10000 });
  ok(true, 'Appairage : refus du hub, motif affiché');
  eq((await b.locator('main div.ph span').filter({ hasText: /^Refusée/ }).first().innerText()).trim(), 'Refusée', 'Appairage : motif long, pastille « Refusée » seule');
  await pr.setViewportSize({ width: 360, height: 800 });
  const l360 = await pr.evaluate(() => document.documentElement.scrollWidth);
  ok(l360 <= 360, `Appairage refusé (motif long), 360 px : rien ne dépasse (${l360} px)`);
  await pr.setViewportSize({ width: 1440, height: 900 });
  await b.locator('[data-ra="annuler"]').first().click();
  await pr.waitForTimeout(800);
  // Port d'un service sans HTTPS (celui de la Station) : le message parle aussi du port.
  b = await aller(pr, st, 'reglages-appairage.html');
  await saisir(b, '[data-k="ap:host"]', new URL(st.url).host);
  await b.locator('[data-ra="relier"]').click();
  await b.getByText(/^Hub injoignable\..*port HTTPS des Stations\.$/).waitFor({ timeout: 15000 });
  ok(true, 'Appairage : hub injoignable, vérifier aussi le port HTTPS des Stations');
  await b.locator('[data-ra="annuler"]').first().click();
  await b.locator('[data-ra="relier"]').waitFor({ timeout: 8000 });
  // Réponse pour une autre demande : message sur l'identité, puis abandon annoncé sans échange avec le hub.
  hub.etat = 'pending'; hub.motif = null; hub.autreDemande = true;
  b = await aller(pr, st, 'reglages-appairage.html');
  await saisir(b, '[data-k="ap:host"]', '127.0.0.1:' + hub.port);
  await b.locator('[data-ra="relier"]').click();
  await b.getByText('Vérifiez l’identité du hub auprès de l’exploitant.', { exact: true }).waitFor({ timeout: 15000 });
  await b.locator('[data-ra="annuler"]').first().click();
  const reste = b.locator('[data-retour-reglage]').getByText(/pas confirmé son retrait/);
  await reste.waitFor({ timeout: 8000 });
  ok(await reste.isVisible(), 'Appairage : la page dit que le retrait n’est pas confirmé');
  b = await aller(pr, st, 'reglages-appairage.html');
  ok(/Demande abandonnée/.test(await b.locator('[data-demande-restee]').innerText()), 'Appairage : rappel gardé après un rechargement');
  ok(!hub.recu.some((x) => x[1] === `/api/v1/pairing/${hub.id}/withdraw`), 'Appairage : aucun échange avec un hub à vérifier');
  hub.autreDemande = false;
  // Nouvelle demande acceptée → liaison enregistrée, relance, page « reliée ».
  hub.etat = 'pending'; hub.motif = null;
  b = await aller(pr, st, 'reglages-appairage.html');
  await saisir(b, '[data-k="ap:host"]', '127.0.0.1:' + hub.port);
  eq(await b.locator('[data-k="ap:port"]').count(), 0, 'Ancien hub : adresse et port dans le même champ');
  await b.locator('[data-ra="relier"]').click();
  await b.locator('[aria-label^="Code à comparer"]').first().waitFor({ timeout: 15000 }).catch(async (e) => {
    console.error('page : ' + (await b.locator('main').innerText()).slice(0, 400) + ' ; ' + (await b.locator('main [role=status]').first().innerText()) + ' ; réponses ' + JSON.stringify(pr.reponses) + ' ; hub ' + JSON.stringify(hub.recu.slice(-5).map((x) => [x[0], x[1]])) + fs.readFileSync(path.join(st.dir, 'station.log'), 'utf8').slice(-800));
    throw e;
  });
  const pid = st.proc.pid;
  hub.etat = 'accepted';
  await st.relance(pid);
  const set = await st.lire('/api/settings');
  ok(set.pipelines.some((q) => q.hub_link), 'Appairage : liaison au hub enregistrée dans station.toml (relue)');
  const rg = await st.lire('/api/vigie/reglages');
  eq(rg.pairing.hubs[0].ca_sha256, hub.empreinte, 'Appairage : empreinte de l\'AC du hub (SHA-256) = celle du faux hub');
  await pr.waitForTimeout(3000);
  b = await aller(pr, st, 'reglages-appairage.html');
  const t = await b.locator('main').innerText();
  ok(/relié au hub/.test(t) && t.includes(hub.empreinte.slice(0, 11)), 'Appairage : page « reliée », empreinte du certificat du hub');
  ok(t.includes(hub.code), 'Appairage : code comparé rappelé après la relance');
  // Finitions : une ancienne liaison que la Station dit encore « done », vue depuis une page neuve (autre
  // onglet, rien de suivi) : aucune annonce « Liaison enregistrée : la station redémarre ».
  {
    const p2 = await ouvrir(nav, st);
    await p2.route('**/api/vigie/reglages', async (x) => {
      const r = await x.fetch();
      const j = await r.json();
      j.pairing.flow = { legacy: true, code: hub.code, pipelines: [set.pipelines[0].id], remaining_ms: 400000, ttl_ms: 600000 };
      await x.fulfill({ response: r, json: j });
    });
    let polls = 0;
    await p2.route('**/api/pairing/poll', (x) => { polls++; return x.fulfill({ json: { state: 'done', code: hub.code } }); });
    const b2 = await aller(p2, st, 'reglages-appairage.html');
    await p2.waitForTimeout(4000);
    const annonce = await b2.locator('main [role=status]').allInnerTexts();
    ok(!annonce.some((x) => /la station redémarre/.test(x)), 'Appairage : ancienne liaison encore « done » (page neuve) → pas d\'annonce « Liaison enregistrée » (' + JSON.stringify(annonce) + ')');
    ok(polls >= 1 && polls <= 4, `Appairage : ancienne liaison encore « done » → pas de boucle (${polls} interrogation(s) en 4 s)`);
    await sansFaute(p2, 'reglages-appairage.html (ancienne liaison « done »)');
    await p2.ctx.close();
  }
  // Liaison retirée (hub_remove) : deux clics.
  const r = b.locator('[data-ra="retirerLiaison"]').first();
  await r.click();
  const pid2 = st.proc.pid;
  await r.click();
  await st.relance(pid2);
  ok(!(await st.lire('/api/settings')).pipelines.some((q) => q.hub_link), 'Appairage : liaison retirée (relue)');
  // Inconnu : /api/vigie/reglages illisible → bloc « Donnée inconnue » avec la raison.
  await pr.route('**/api/vigie/reglages', (x) => x.fulfill({ status: 500, contentType: 'application/json', body: '{"code":"panne","error":"lecture impossible"}' }));
  b = await aller(pr, st, 'reglages-appairage.html');
  ok((await b.locator('main .vide[role=status]').innerText()).includes('lecture impossible'), 'Appairage : état de l\'appairage illisible → « Donnée inconnue » et sa raison');
  await pr.unroute('**/api/vigie/reglages');
  hub.fermer();
  pr.fautes = pr.fautes.filter((f) => !/status of 500/.test(f));
  await sansFaute(pr, 'reglages-appairage.html');
  await pr.ctx.close();
}

async function pageEtats(nav, st) {
  const pr = await ouvrir(nav, st);
  const b = await aller(pr, st, 'reglages-etats-vides.html');
  eq(await b.locator('main .cat > section.p').count(), 3, 'États vides : trois cartes (vide, désactivé, inconnu)');
  ok((await b.locator('main').innerText()).includes('Le bloc a des données'), 'États vides : état actuel du bloc sur cette Station (avec données)');
  await sansFaute(pr, 'reglages-etats-vides.html');
  await pr.ctx.close();
}

// Ancienne Station en mode simple (clé `mode = "simple"` d'un ancien station.toml, acceptée et ignorée) à
// un récepteur : toutes les fonctions, 4 récepteurs au plus ; un deuxième récepteur s'ajoute par la page
// Station (« Ajouter un récepteur »).
async function ancienneSimple(nav, a) {
  const st = new Station(a.station, a.faux, { chaines: ['toit'], mode: 'simple' });
  try {
    await st.lancer();
    await st.connexion();
    const vg0 = await st.lire('/api/vigie');
    ok(!('mode' in vg0) && vg0.max_receivers === 4, 'Ancienne clé « mode = simple » : ignorée, 4 récepteurs au plus');
    const pr = await ouvrir(nav, st);
    const b = await aller(pr, st, 'reglages-station.html');
    const p = await portLibre();
    const faux = spawn(a.faux, ['rtcm', '12479', String(p)], { stdio: 'ignore' });
    st.procs.push(faux);
    await choisir(b, '[data-form="rx"] [data-f="device"]', '');
    await b.locator('[data-form="rx"] [data-f="address"]').fill('127.0.0.1:' + p);
    const pid = st.proc.pid;
    await b.locator('[data-ra="rxAjout"]').click();
    await st.relance(pid);
    const vg = await st.lire('/api/vigie');
    eq([vg.mode, vg.receivers], [undefined, 2], 'Ancienne Station simple : deuxième récepteur ajouté, 2 récepteurs');
    await sansFaute(pr, 'ancienne Station simple');
    await pr.ctx.close();
  } finally { st.arreter(); st.nettoyer(); }
}

// Ancienne Station Master : nom du programme rtkc-station-master et trace
// mode-transition/legacy-edition → réglages gardés, toutes les fonctions, aucun interrupteur de mode.
async function master(nav, a) {
  const st = new Station(a.station, a.faux, { chaines: ['toit'], nom: 'rtkc-station-master', master: true });
  try {
    await st.lancer();
    await st.connexion();
    const vg = await st.lire('/api/vigie');
    ok(!('mode' in vg) && vg.max_receivers === 4, 'Ancienne Master (un récepteur) : 4 récepteurs au plus, aucun mode');
    const set = await st.lire('/api/settings');
    eq([set.station.name, set.pipelines.length, set.pipelines[0].outputs.length], ['Essai Vigie', 1, 2], 'Ancienne Master : réglages gardés (nom, récepteur, sorties)');
    const pr = await ouvrir(nav, st);
    const b = await aller(pr, st, 'reglages-avance.html');
    eq(await b.locator('[data-ra="pro"], [data-form="mode"]').count(), 0, 'Ancienne Master : aucun interrupteur de mode dans la page');
    eq(await b.locator('[role="switch"][data-ra]').count(), 3, 'Ancienne Master : les trois fonctions dans la page');
    await sansFaute(pr, 'ancienne Master');
    await pr.ctx.close();
  } finally { st.arreter(); st.nettoyer(); }
}

if (require.main === module) (async () => {
  const a = args();
  const nav = await navigateur();
  try {
    if (a.page === 'reglages-appairage.html') {
      await accordImmediat(nav, a);
      await pageLiaison(nav, a, ['toit']);
      await pageLiaison(nav, a, ['toit', 'mat']);
    }
    {
      const st = new Station(a.station, a.faux, { chaines: ['toit', 'mat'] });
      try {
        await st.lancer();
        await st.connexion();
        const vg = await st.lire('/api/vigie');
        ok(!('mode' in vg) && vg.max_receivers === 4, 'Station d\'essai : aucun mode, 4 récepteurs au plus');
        await affichage(nav, st, a.page);
        if (/^reglages(-r\d)?\.html$/.test(a.page)) await pageRecepteur(nav, st, a.page);
        else if (a.page === 'reglages-station.html') await pageStation(nav, st);
        else if (a.page === 'reglages-donnees.html') await pageDonnees(nav, st);
        else if (a.page === 'reglages-avance.html') await pageAvance(nav, st, a);
        else if (a.page === 'reglages-appairage.html') await pageAppairage(nav, st);
        else if (a.page === 'reglages-etats-vides.html') await pageEtats(nav, st);
        if (a.page === 'reglages.html') {
          await messagesRtcm(nav, st);
          await reglagesEnvoi(nav, st);
          await premierEnregistrement(nav, st);
        }
      } finally { st.arreter(); st.nettoyer(); }
    }
    if (a.page === 'reglages-avance.html') { await ancienneSimple(nav, a); await master(nav, a); }
    console.log(`${a.page} : ${n} vérifications, tout est bon`);
  } finally { await nav.close(); }
})().catch((e) => { console.error(e); process.exit(1); });

module.exports = { FauxHub, Station, ouvrir, aller, navigateur, saisir };

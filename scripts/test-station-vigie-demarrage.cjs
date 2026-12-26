// SPDX-License-Identifier: AGPL-3.0-or-later
// node scripts/test-station-vigie-demarrage.cjs
// Fichiers embarqués, toutes les réponses en mémoire. Aucun serveur ni matériel.
"use strict";
const fs = require("node:fs"), path = require("node:path"), assert = require("node:assert/strict");
const { chromium } = require("playwright-core");
const ui = path.resolve(__dirname, "../c_port/station-reseau/vigie");
const pages = fs.readdirSync(ui).filter(f => f.endsWith(".html"));
const origine = "http://127.0.0.1:9";
const instant = Date.parse("2026-12-26T14:00:00Z");
function simuler() {
  const etat = { now_ms: instant, pipelines: [], logged_in: true, health: "ok" };
  const vigie = { pipelines: [], max_receivers: 4, receivers: 0, demarrage: { masque: false }, detectes: [] };
  const reglages = { pipelines: [], ports: [], station: {} }, position = { pipelines: [] };
  const api = {
    "/api/vigie": vigie, "/api/status": etat, "/api/settings": reglages, "/api/position": position,
    "/api/agents": { diagnoses: [] }, "/api/login": { logged_in: true, configured: false },
    "/api/maintenance": { open: false }, "/api/vigie/24h": { points: [] }, "/api/vigie/rtcm": { outputs: [] }
  };
  function recevoir() {
    const rx = { id: "base", inputs: [{ kind: "serial", state: "receiving", device: "/dev/ttyUSB0" }],
      outputs: [{ kind: "rinex", index: 0 }], sky: [{ sat: "G03", sys: "G", cnr: { L1: 43 } }] };
    etat.pipelines = [rx];
    vigie.pipelines = [{ id: "base", label: "Ma station", receiver: { model: "UM980" } }];
    vigie.receivers = 1;
    reglages.pipelines = [rx];
    position.pipelines = [{ id: "base", declared: false }];
    return rx;
  }
  return { api, etat, vigie, reglages, position, recevoir, ecritures: [], controles: [] };
}
async function verifier(nav, lg, largeur) {
  const p = await nav.newPage({ viewport: { width: largeur, height: 844 }, locale: lg, timezoneId: "Europe/Paris" });
  p.setDefaultTimeout(5000);
  const erreurs = [], fr = lg === "fr";
  let s = simuler(), vue;
  p.on("pageerror", e => erreurs.push(e.message));
  await p.clock.setFixedTime(new Date(instant));
  await p.addInitScript(l => {
    localStorage.setItem("rtkc.lang", l);
    localStorage.setItem("rtkc.animations", "off");
  }, lg);
  await p.route("**/*", r => {
    const req = r.request(), url = new URL(req.url()), route = url.pathname;
    if (url.origin !== origine) { erreurs.push(req.url()); return r.abort(); }
    if (route.startsWith("/api/")) {
      if (req.method() === "GET") {
        if (route === "/api/records/check") s.controles.push(Object.fromEntries(url.searchParams));
        return r.fulfill({ json: s.api[route] || {} });
      }
      s.ecritures.push([route, req.postDataJSON()]);
      if (req.method() !== "POST") { erreurs.push(req.method()); return r.abort(); }
      if (route === "/api/vigie/demarrage/masquer") {
        s.vigie.demarrage.masque = true;
        return r.fulfill({ json: { masque: true } });
      }
      if (route === "/api/settings/apply") {
        return r.fulfill({ status: 202, json: { applied: true, restart_in_s: 2 } });
      }
      if (route === "/api/pairing/start") return r.fulfill({ status: 422, json: { error: "Essai refusé" } });
      erreurs.push(route);
      return r.abort();
    }
    const nom = path.basename(route);
    if (nom === "pages.js") return r.fulfill({ contentType: "text/javascript", body: "var VIGIE_PAGES=" + JSON.stringify(pages) });
    const fichier = path.join(route.includes("/polices/") ? path.resolve(ui, "../../vigie/polices") : ui, nom);
    if (!fs.existsSync(fichier)) return r.fulfill({ status: 404, body: "" });
    if (nom === "presentation.js") {
      const crochet = "const inscrire=Vigie.page;Vigie.page=function(def){const f=def.contenu;" +
        "def.contenu=function(l,d,o){window.relire=o.rafraichir;return f.apply(this,arguments)};return inscrire(def)};";
      return r.fulfill({ contentType: "text/javascript", body: fs.readFileSync(fichier, "utf8") + "\n" + crochet });
    }
    return r.fulfill({ path: fichier });
  });
  const principal = p.locator('[data-lang="' + lg + '"] main');
  const accueil = principal.locator("[data-debut]"), liste = principal.locator(".demarrage");
  const ouvrir = async nom => {
    vue = nom;
    await p.goto(origine + "/vigie/" + nom);
    await principal.locator("h1").first().waitFor();
  };
  const relire = () => p.evaluate(() => window.relire());
  const verifierVue = async () => {
    assert(await p.evaluate(() => document.documentElement.scrollWidth <= innerWidth), "débordement " + vue);
    assert.deepEqual(erreurs, []);
  };
  const neutre = async () => {
    assert(await accueil.isVisible(), "bandeau de démarrage");
    assert.equal(await principal.locator(".reponse-err,[data-relancer],[data-rappel-mdp],input[type=password]").count(), 0);
    assert.equal(await principal.evaluate(main => {
      const rouge = document.createElement("span");
      rouge.style.color = "var(--err)";
      main.append(rouge);
      const couleur = getComputedStyle(rouge).color;
      rouge.remove();
      return Array.from(main.querySelectorAll("*")).some(x => x.getClientRects().length &&
        [getComputedStyle(x).backgroundColor, getComputedStyle(x).color].includes(couleur));
    }), false, "aucun rouge");
    assert.doesNotMatch(await principal.innerText(), /\b(?:admin|nmea_only|to_configure|no_observations|same_device)\b/i);
    await verifierVue();
  };
  try {
    await ouvrir("accueil.html");
    assert.equal(await p.locator('[data-lang="' + lg + '"] .tabs a').count(), 6, "tous les menus");
    assert.equal(await accueil.locator("h1").innerText(), fr ? "Station prête. Branchez un récepteur." : "Station ready. Plug in a receiver.");
    assert.equal(await liste.locator("h2").innerText(), fr ? "Pour commencer" : "Getting started");
    assert.equal(await liste.locator("dt").count(), 3);
    assert(await liste.locator('a[href^="systeme-sauvegardes.html"]').isVisible());
    assert.equal(await principal.locator("[data-rx],[data-detail-rx],.g").count(), 0);
    assert.doesNotMatch(await principal.innerText(), /(?:Récepteur|Receiver) 1\b/);
    await neutre();
    // L’état est relu sur la page en cours, sans action ni commande.
    const a = { path: "/dev/ttyAMA0", state: "probing", observations: false };
    const b = { path: "/dev/serial/by-id/port-2", state: "to_configure", observations: true, baud: 57600 };
    s.vigie.detectes = [a];
    await relire();
    assert.match(await liste.innerText(), fr ? /Écoute de \/dev\/ttyAMA0/ : /Listening on \/dev\/ttyAMA0/);
    const utiliser = liste.locator("[data-utiliser]");
    for (const [motif, message, choix] of [
      ["busy", fr ? /autre programme/ : /another program/, false],
      ["denied", fr ? /Relancez l'installation/ : /Run the installer/, false],
      ["nothing", fr ? /aucune donnée reconnue/ : /no recognised data/, true],
      ["no_observations", fr ? /pas de mesures/ : /no satellite measurements/, true],
      ["nmea_only", fr ? /que sa position/ : /only sends its position/, true]
    ]) {
      a.reason = motif;
      a.state = choix ? "to_configure" : "error";
      await relire();
      assert.match(await liste.innerText(), message);
      assert.equal(await utiliser.count(), Number(choix));
      await neutre();
    }
    assert.deepEqual(s.ecritures, []);
    a.state = "added";
    a.reason = null;
    await relire();
    assert.match(await principal.innerText(), fr ? /redémarre/ : /restarting/);
    assert.deepEqual(s.ecritures, []);
    s.vigie.detectes = [];
    const rx = s.recevoir();
    await relire();
    assert.match(await accueil.innerText(), fr ? /Récepteur reçu\. Rien n'est envoyé/ : /Receiver connected\. Nothing is being sent/);
    assert(await liste.locator('a[href="etat-ciel.html"]').isVisible());
    assert(await liste.locator('a[href="reglages.html#position"]').isVisible());
    assert(await liste.locator('a[href="reglages.html#ajouter"]').isVisible());
    assert(await liste.locator('a[href="reglages-appairage.html"]').isVisible());
    await neutre();
    const jour = { name: "BASE00FRA_R_20263600000_01D_30S_MO.rnx.gz", size: 34567, epochs: 420, expected_epochs: 2880, complete: false };
    const clos = { name: "BASE00FRA_R_20263590000_01D_30S_MO.rnx.gz", size: 84567, epochs: 2735, expected_epochs: 2880, complete: false };
    const captation = { pipeline: "base", kind: "rinex", index: 0, days: [{ day: "20261226", files: [jour] }] };
    s.api["/api/records"] = { recordings: [captation] };
    const pret = liste.locator("a[download]");
    await relire();
    assert.match(await liste.innerText(), fr ? /3,5 h sur 24/ : /3\.5 of 24 h/, "420 époques à 30 s, indépendamment de l’heure");
    Object.assign(jour, { epochs: 2880, complete: true });
    await relire();
    assert.equal(await pret.count(), 0, "jour UTC non terminé");
    captation.days.push({ day: "20261225", files: [clos] });
    await relire();
    assert.equal(await pret.count(), 0);
    assert.match(await liste.innerText(), fr ? /a des coupures/ : /has gaps/);
    Object.assign(clos, { epochs: 2736, complete: true });
    await relire();
    await pret.waitFor();
    assert.deepEqual(await pret.evaluate(x => Object.fromEntries(new URL(x.href).searchParams)), {
      pipeline: "base", index: "0", path: "20261225/" + clos.name
    });
    assert.match(await liste.innerText(), fr ? /Coller le rapport/ : /Paste the report/);
    assert.deepEqual(s.controles, [], "époques fournies par l’inventaire");
    delete jour.epochs;
    delete clos.epochs;
    delete clos.complete;
    s.api["/api/records/check"] = { epochs: 2735, interval_s: 30, conform: true };
    await relire();
    await relire();
    assert.equal(await pret.count(), 0, "sous 95 %");
    assert.deepEqual(s.controles, [{ pipeline: "base", index: "0", path: "20261225/" + clos.name }]);
    clos.size++;
    s.api["/api/records/check"].epochs = 2736;
    await relire();
    assert.equal(await pret.count(), 1, "95 % exactement");
    assert.equal(s.controles.length, 2, "fichier modifié");
    captation.days = [];
    await verifierVue();
    rx.inputs[0].state = "absent";
    await relire();
    assert.match(await accueil.innerText(), /UM980/);
    await neutre();
    rx.inputs[0].state = "receiving";
    rx.outputs.push({ kind: "ntrip", label: "caster.example:2101/BASE", state: "error", index: 1 });
    await relire();
    assert.equal(await accueil.count(), 0);
    assert(await principal.locator(".reponse-err [data-relancer]").isVisible(), "une vraie panne est signalée");
    assert.match(await liste.innerText(), /caster\.example:2101 \/ BASE/);
    s.position.pipelines[0].declared = true;
    await relire();
    assert.equal(await liste.count(), 0, "liste complète");
    assert.deepEqual(s.ecritures, [], "la page n’enregistre rien d’elle-même");
    rx.outputs.pop();
    await relire();
    await liste.locator("[data-masquer-debut]").click();
    await liste.waitFor({ state: "detached" });
    assert.deepEqual(s.ecritures, [["/api/vigie/demarrage/masquer", {}]]);
    await neutre();
    s.vigie.demarrage = null;
    await relire();
    assert.equal(await accueil.count() + await liste.count(), 0, "station déjà réglée");
    // Station déjà réglée : seule une proposition utilisable, sans ajout.
    s.vigie.detectes = [b, { path: "/dev/ttyUSB0", state: "to_configure", observations: false },
      { path: "/dev/ttyUSB1", state: "same_device", observations: true }];
    s.reglages.ports = [{ path: "/dev/ttyUSB0", label: "Autre port" }, { path: b.path, label: "Port choisi" }];
    s.reglages.devices = { devices: [{ label: "Test", detection: b }] };
    await relire();
    const ajouter = principal.locator(".proposition a");
    assert.equal(await ajouter.count(), 1);
    assert.equal(s.ecritures.length, 1, "seul le masquage précédent a été demandé");
    await ajouter.click();
    const ajout = principal.locator("#ajout-recepteur");
    await ajout.locator('[data-f="device"]').waitFor();
    assert.equal(await ajout.locator('[data-f="device"]').inputValue(), b.path);
    assert.equal(await ajout.locator('[data-f="baud"]').inputValue(), "57600");
    assert.equal(await ajout.evaluate(x => x === document.activeElement), true);
    for (const resume of await principal.locator("details.pli > summary").all()) {
      if (!await resume.evaluate(x => x.parentElement.open)) await resume.click();
    }
    assert.doesNotMatch(await principal.innerText(), /to_configure|same_device/);
    await verifierVue();
    s = simuler();
    a.state = "to_configure";
    a.reason = b.reason = "several";
    a.observations = true;
    a.baud = 115200;
    s.vigie.detectes = [a, b];
    await ouvrir("accueil.html");
    assert.equal(await utiliser.count(), 2);
    assert.deepEqual(s.ecritures, []);
    await utiliser.nth(1).click();
    await principal.locator("[data-relance]").waitFor();
    assert.deepEqual(s.ecritures, [["/api/settings/apply", {
      change: { op: "receiver_add", input: { kind: "serial", device: b.path, baud: 57600 }, rinex: true }
    }]]);
    s = simuler();
    s.vigie.detectes = [{ path: a.path, state: "to_configure", reason: "nmea_only", observations: false, baud: null }];
    await ouvrir("accueil.html");
    await utiliser.click();
    await principal.locator("[data-relance]").waitFor();
    assert.deepEqual(s.ecritures, [["/api/settings/apply", {
      change: { op: "receiver_add", input: { kind: "serial", device: a.path, baud: 115200 } }
    }]]);
    s.recevoir();
    await p.evaluate(() => { void window.relire(); });
    await p.waitForURL("**/systeme-entretien.html#config-r1");
    await principal.locator("#apercu-config").waitFor();
    assert.equal(s.ecritures.length, 1, "aucune commande de maintenance");
    await verifierVue();
    s = simuler();
    for (const nom of ["etat-ciel", "etat-position", "reglages", "systeme-entretien", "reglages-appairage"]) {
      await ouvrir(nom + ".html");
      const vide = principal.locator("[data-sans-recepteur]");
      assert.match(await vide.innerText(), fr ? /Aucun récepteur pour l'instant/ : /No receiver yet/);
      assert(await vide.locator('a[href="reglages-station.html#ajout-recepteur"]').isVisible());
      assert.equal(await principal.locator('[data-ra="relier"]:enabled,#mopen').count(), 0);
      await verifierVue();
    }
    await ouvrir("etat-liaisons.html");
    assert(await principal.locator(".etape-liaison").first().evaluate(x => x.firstElementChild.style.color === "var(--mut)"));
    assert.deepEqual(s.ecritures, []);
    s.recevoir();
    await ouvrir("reglages-appairage.html");
    await principal.locator('[data-k="ap:host"]').fill("hub.example");
    await principal.locator('[data-k="ap:port"]').fill("8888");
    await principal.locator('[data-ra="relier"]').click();
    const alerte = principal.locator("p[role=alert]");
    await alerte.waitFor();
    await relire();
    assert.match(await alerte.innerText(), /hub\.example:8888.*Essai refusé/);
    assert.equal(s.ecritures.length, 1);
    await verifierVue();
    console.log("ok    " + lg + " " + largeur + " px · démarrage, choix, RINEX, débranchement, masquage, pages vides et message du hub");
  } catch (e) { throw Error([lg, largeur, vue, erreurs, e.stack].join(" · ")); }
  finally { await p.close(); }
}
(async () => {
  const nav = await chromium.launch({ executablePath: process.env.CSP_CHROME || undefined });
  try {
    for (const lg of ["fr", "en"]) for (const largeur of [390, 1440]) await verifier(nav, lg, largeur);
  } finally { await nav.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });

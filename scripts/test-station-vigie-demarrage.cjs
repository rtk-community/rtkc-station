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
  return { api, etat, vigie, reglages, position, recevoir, ecritures: [] };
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
      if (req.method() === "GET") return r.fulfill({ json: s.api[route] || {} });
      s.ecritures.push([route, req.postDataJSON()]);
      if (req.method() !== "POST") { erreurs.push(req.method()); return r.abort(); }
      if (route === "/api/vigie/demarrage/masquer") {
        s.vigie.demarrage.masque = true;
        return r.fulfill({ json: { masque: true } });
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
    const rx = s.recevoir();
    await relire();
    assert.match(await accueil.innerText(), fr ? /Récepteur reçu\. Rien n'est envoyé/ : /Receiver connected\. Nothing is being sent/);
    assert(await liste.locator('a[href="etat-ciel.html"]').isVisible());
    assert(await liste.locator('a[href="reglages.html#position"]').isVisible());
    assert(await liste.locator('a[href="reglages.html#ajouter"]').isVisible());
    assert(await liste.locator('a[href="reglages-appairage.html"]').isVisible());
    await neutre();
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
    console.log("ok    " + lg + " " + largeur + " px · démarrage, débranchement, masquage, pages vides et message du hub");
  } catch (e) { throw Error([lg, largeur, vue, erreurs, e.stack].join(" · ")); }
  finally { await p.close(); }
}
(async () => {
  const nav = await chromium.launch({ executablePath: process.env.CSP_CHROME || undefined });
  try {
    for (const lg of ["fr", "en"]) for (const largeur of [390, 1440]) await verifier(nav, lg, largeur);
  } finally { await nav.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });

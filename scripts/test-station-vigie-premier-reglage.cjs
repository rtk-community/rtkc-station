// SPDX-License-Identifier: AGPL-3.0-or-later
// node scripts/test-station-vigie-premier-reglage.cjs
// Fichiers embarqués, toutes les réponses en mémoire. Aucun serveur ni matériel.
"use strict";
const fs = require("node:fs"), path = require("node:path"), assert = require("node:assert/strict");
const { chromium } = require("playwright-core");
const ui = path.resolve(__dirname, "../c_port/station-reseau/vigie");
const pages = fs.readdirSync(ui).filter(f => f.endsWith(".html"));
const origine = "http://127.0.0.1:9";
const instant = Date.parse("2026-12-26T14:00:00Z");
async function verifier(nav, lg, largeur) {
  const p = await nav.newPage({ viewport: { width: largeur, height: 844 }, locale: lg });
  await require("./vigie-ouvrir.cjs")(p);
  p.setDefaultTimeout(5000);
  const erreurs = [], fr = lg === "fr", ecritures = [], essais = [], rapports = [];
  p.on("pageerror", e => erreurs.push(e.message));
  const cle = "ed25519:" + Buffer.alloc(32, 7).toString("base64");
  const q = { id: "base", enabled: true, inputs: [{ kind: "serial", device: "port-fictif", baud: 115200, label: "USB" }],
    outputs: [], station: { station_id: null, has_position: false }, msm_station_id: 0, secours: [], complete: [] };
  const set = { station: { name: "Essai", tagline: "Titre", update_signing_key: cle }, pipelines: [q], ports: [], copies: [], journal: [] };
  const api = {
    "/api/settings": set, "/api/login": { logged_in: true, local_access: true, configured: false },
    "/api/status": { name: "Essai", logged_in: true, local_access: true, now_ms: instant, pipelines: [{ id: "base", outputs: [] }] },
    "/api/vigie": { pipelines: [{ id: "base", label: "Récepteur" }], max_receivers: 4 },
    "/api/position": { pipelines: [{ id: "base", declared: false, llh: null }] }
  };
  const rapport = { service_name: "Essai", llh: [-45, -2, 20], arp_llh: [-45, -2, 21.25], point: "marker", frame: "ITRF2020",
    origin: "calcul", sigma_neu_m: [0.001, 0.002, 0.003], epoch: "2026.1", warnings: ["<signal>"] };
  let liberation;
  const retenue = new Promise(resolve => { liberation = resolve; });
  await p.addInitScript(l => {
    if (location.protocol !== "http:") return; // about:blank n’a pas de stockage.
    localStorage.setItem("rtkc.lang", l);
    localStorage.setItem("rtkc.animations", "off");
  }, lg);
  await p.route("**/*", async r => {
    const req = r.request(), url = new URL(req.url()), route = url.pathname;
    if (url.origin !== origine) { erreurs.push(req.url()); return r.abort(); }
    if (route.startsWith("/api/")) {
      if (req.method() === "GET") return r.fulfill({ json: api[route] || {} });
      if (req.method() !== "POST") { erreurs.push(req.method()); return r.abort(); }
      const corps = req.postDataJSON();
      if (route === "/api/position/parse") {
        rapports.push(corps);
        return r.fulfill({ json: rapport });
      }
      if (route === "/api/setup/test-caster") {
        essais.push(corps);
        await retenue;
        return r.fulfill({ json: essais.length === 1 ? { ok: false, code: "auth_refused" } : { ok: true, code: "ok" } });
      }
      if (route === "/api/settings/apply") {
        ecritures.push(corps.change);
        return r.fulfill({ status: 202, json: { applied: true, restart_in_s: 2 } });
      }
      erreurs.push(route);
      return r.abort();
    }
    const nom = path.basename(route);
    if (nom === "pages.js") return r.fulfill({ contentType: "text/javascript", body: "var VIGIE_PAGES=" + JSON.stringify(pages) });
    const fichier = path.join(route.includes("/polices/") ? path.resolve(ui, "../../vigie/polices") : ui, nom);
    return fs.existsSync(fichier) ? r.fulfill({ path: fichier }) : r.fulfill({ status: 404, body: "" });
  });
  const principal = p.locator('[data-lang="' + lg + '"] main');
  const $ = sel => principal.locator(sel);
  const champ = (form, nom) => $('[data-form="' + form + '"] [data-f="' + nom + '"]');
  const pos = n => champ("position", n), sortie = n => champ("sortie", n);
  const ouvrir = async nom => {
    await p.goto("about:blank");
    await p.goto(origine + "/vigie/" + nom);
    await $("h1").first().waitFor();
  };
  const appliquer = async bouton => {
    const [rep] = await Promise.all([p.waitForResponse(r => r.url().endsWith("/api/settings/apply")), bouton.click()]);
    assert.equal(rep.status(), 202);
    return rep.request().postDataJSON().change;
  };
  const verifierVue = async () => {
    assert(await p.evaluate(() => document.documentElement.scrollWidth <= innerWidth), "débordement " + p.url());
    assert.deepEqual(erreurs, []);
  };
  try {
    await ouvrir("reglages.html#position");
    assert.equal(await pos("station_id").inputValue(), "0", "zéro réellement reçu");
    assert(await pos("station_id").evaluate(x => x.required));
    await $("#pf-read").click();
    assert.equal(rapports.length, 0);
    await $("#pf-text").fill("rapport simulé");
    await $("#pf-read").click();
    await $("#pf-resultat").waitFor();
    assert.deepEqual(rapports, [{ text: "rapport simulé" }]);
    const lu = await $("#pf-resultat").innerText();
    for (const mot of ["Essai", "ITRF2020", "2026.1", "<signal>", "ARP", fr ? "Sud" : "South", fr ? "Ouest" : "West"]) assert(lu.includes(mot), mot);
    assert.equal(await $("signal").count(), 0);
    await verifierVue();
    await $("#pf-cancel").click();
    assert.equal(await $("#pf-use").count(), 0);
    assert.equal(await pos("lat").inputValue(), "");
    await $("#pf-read").click();
    await $("#pf-frame").fill("ITRF2014");
    await $("#pf-origin").fill("rapport modifié");
    await $("#pf-use").click();
    assert.equal(await pos("lat").inputValue(), fr ? "-45,000000000" : "-45.000000000");
    assert.equal(await pos("h").inputValue(), fr ? "21,2500" : "21.2500");
    assert.equal(await pos("frame").inputValue(), "ITRF2014");
    assert.equal(await pos("origin").inputValue(), "rapport modifié");
    const dlg = p.locator("dialog.voile");
    for (const id of ["", "4096", "-1", "3.5"]) {
      await pos("station_id").fill(id);
      await $("[data-ra=position]").click();
      assert.match(await $("[data-message=position]").innerText(), /4095/);
      assert.equal(await dlg.count(), 0);
    }
    await pos("station_id").fill("4095");
    await $("[data-ra=position]").click();
    await dlg.waitFor();
    assert.match(await dlg.innerText(), /4095/);
    await dlg.locator("[data-non]").click();
    assert.deepEqual(ecritures, []);
    assert.equal(await pos("station_id").inputValue(), "4095");
    await $("[data-ra=position]").click();
    assert.deepEqual(await appliquer(dlg.locator("[data-oui]")), {
      op: "position_set", pipeline: "base", lat: -45, lon: -2, h: 21.25, station_id: 4095, frame: "ITRF2014", origin: "rapport modifié"
    });
    q.msm_station_id = null;
    await ouvrir("reglages.html#position");
    assert.equal(await pos("station_id").inputValue(), "", "aucune valeur inventée");
    q.msm_station_id = 512;
    await ouvrir("reglages.html#position");
    assert.equal(await pos("station_id").inputValue(), "512");
    q.station.station_id = 0;
    await ouvrir("reglages.html#position");
    assert.equal(await pos("station_id").count(), 0, "table existante");
    for (const [k,v] of Object.entries({ lat: "41", lon: "1", h: "150" })) await pos(k).fill(v);
    await $("[data-ra=position]").click();
    assert(!Object.hasOwn(await appliquer(dlg.locator("[data-oui]")), "station_id"));

    await ouvrir("reglages.html#ajouter");
    const bouton = $("[data-ra=essayer-caster]"), message = $("[data-message=essai-caster]");
    await bouton.click();
    assert((await message.innerText()).length > 0);
    const secret = "essai-simule-" + largeur;
    for (const [k,v] of Object.entries({ host: "127.0.0.1", mountpoint: "ESSAI", user: "essai", password: secret, port: "65536" })) await sortie(k).fill(v);
    await bouton.click();
    assert.equal(essais.length, 0);
    await sortie("port").fill("2101");
    await sortie("tls").selectOption("1");
    await Promise.all([p.waitForRequest(r => r.url().endsWith("/api/setup/test-caster")), bouton.click()]);
    assert(await bouton.isDisabled(), "essai unique");
    await bouton.evaluate(el => el.click());
    liberation();
    await message.filter({ hasText: fr ? /refusés/ : /refused/ }).waitFor();
    assert.deepEqual(essais, [{ host: "127.0.0.1", mountpoint: "ESSAI", user: "essai", password: secret, version: 2, port: 2101, tls: true }]);
    assert.equal(await sortie("password").inputValue(), secret);
    await bouton.click();
    await message.filter({ hasText: fr ? /acceptée/ : /accepted/ }).waitFor();
    assert.equal(essais.length, 2);
    assert.equal(ecritures.length, 2, "essai sans sauvegarde");
    assert(!(await p.content()).includes(secret));
    assert(!await p.evaluate(s => JSON.stringify([localStorage, sessionStorage]).includes(s), secret));
    await verifierVue();

    const distant = { kind: "ntrip", host: "127.0.0.1", port: 2101, version: 2, mountpoint: "ESSAI" };
    const local = { kind: "ntrip_caster", listen: "127.0.0.1:2101", mountpoint: "ESSAI" };
    for (const sortieMasquee of [distant, local]) {
      q.outputs = [{ index: 0, enabled: true, user_masked: true, has_password: true, ...sortieMasquee }];
      for (const modifie of [false, true]) {
        await ouvrir("reglages.html#sortie-0");
        assert.equal(await sortie("user").inputValue(), "");
        assert.equal(await sortie("user").getAttribute("placeholder"), fr ? "inchangé si vide" : "unchanged if empty");
        if (modifie) await sortie("user").fill("nouveau");
        const ch = await appliquer($("[data-ra=sortie]"));
        if (modifie) assert.equal(ch.user, "nouveau");
        else assert(!Object.hasOwn(ch, "user"));
      }
    }
    await ouvrir("reglages-avance.html");
    assert.equal(await $("#releaseKey").inputValue(), cle);
    const avant = ecritures.length;
    for (const valeur of ["", "ed25519:abc", cle.slice(0, -2) + "B="]) {
      await $("#releaseKey").fill(valeur);
      await $("[data-ra=cle]").click();
      assert.match(await $("[data-message=cle]").innerText(), fr ? /invalide/ : /Invalid/);
    }
    assert.equal(ecritures.length, avant);
    const suivante = "ed25519:" + Buffer.alloc(32, 8).toString("base64");
    await $("#releaseKey").fill(suivante);
    assert.deepEqual(await appliquer($("[data-ra=cle]")), { op: "update_signing_key", key: suivante });
    await verifierVue();
    console.log("ok    " + lg + " " + largeur + " px · rapport, identifiant, caster, nom masqué et clé publique");
  } catch (e) { throw Error([lg, largeur, p.url(), erreurs, e.stack].join(" · ")); }
  finally { liberation(); await p.close(); }
}
(async () => {
  const nav = await chromium.launch({ executablePath: process.env.CSP_CHROME || undefined });
  try {
    for (const lg of ["fr", "en"]) for (const largeur of [390, 1440]) await verifier(nav, lg, largeur);
  } finally { await nav.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });

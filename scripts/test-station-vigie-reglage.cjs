// SPDX-License-Identifier: AGPL-3.0-or-later
// Service réel lancé par reglage_accueil.py sur boucle locale isolée, récepteur simulé.
"use strict";
const assert = require("node:assert/strict");
const { chromium } = require("playwright-core");
const port = Number(process.argv[2]), parcours = process.argv[3] || "neuve";
assert(Number.isInteger(port) && port > 0 && port < 65536);
(async () => {
  const nav = await chromium.launch({ executablePath: process.env.CSP_CHROME || undefined });
  const p = await nav.newPage({ locale: "fr-FR", viewport: { width: 390, height: 840 } });
  const posts = [];
  p.on("pageerror", e => console.error(e.message));
  p.on("response", r => {
    if (r.request().method() === "POST") {
      const chemin = new URL(r.url()).pathname;
      console.log(chemin, r.status());
      posts.push([chemin, r.status()]);
    }
  });
  try {
    await p.goto("http://127.0.0.1:" + port + "/vigie/accueil.html");
    const restauree = parcours === "restaurée";
    const b = p.locator((restauree ? "[data-remplacer]" : "[data-utiliser]") + ":visible");
    await b.waitFor({ timeout: 75000 });
    assert.equal(await b.innerText(), restauree ? "Utiliser et régler ce récepteur pour base" : "Régler le récepteur");
    if (parcours !== "neuve") {
      assert.match(await p.locator("body").innerText(), /Appareil branché, aucune donnée\. Si c'est votre récepteur :/);
    }
    assert.deepEqual(posts, []);
    assert.match(await p.locator("body").innerText(), /y compris une position fixe/);
    await b.click();
    // Station neuve : le mot de passe est choisi au clic, une seule fois, avant tout changement.
    await p.locator("#sm-dlg").waitFor();
    assert.deepEqual(posts, []);
    await p.locator("#sm-mdp1").fill("exemple-local-2026");
    await p.locator("#sm-mdp2").fill("exemple-local-2026");
    await p.locator("#sm-go").click();
    await p.locator("#sm-dlg").waitFor({ state: "detached" });
    assert.deepEqual(posts.shift(), ["/api/login/setup", 200]);
    assert.equal(await p.locator("#reglage-choix:visible").count(), 0);
    const message = p.locator(".reglage-rx:visible");
    if (parcours !== "neuve") {
      await message.filter({ hasText: /déjà des mesures|Réessayer|Ouvrir la maintenance/i }).waitFor({ timeout: 155000 });
      assert.match(await message.innerText(), /envoie déjà des mesures\. Aucun réglage nécessaire/);
      assert.deepEqual(posts.slice(0, 4), [
        [restauree ? "/api/vigie/settings/apply" : "/api/settings/apply", 202], ["/api/maintenance/open", 200],
        ["/api/setup/receiver/configure", 409], ["/api/settings/apply", 202]
      ]);
      // Rien ne reste à régler et aucun autre récepteur n'est proposé.
      await p.goto("about:blank");
      await p.goto("http://127.0.0.1:" + port + "/vigie/accueil.html");
      await p.locator("h1:visible").first().waitFor();
      await p.waitForTimeout(4000);
      assert.equal(await p.locator("[data-utiliser],[data-remplacer],[data-reglage]").count(), 0);
      return;
    }
    await message.filter({ hasText: /Récepteur réglé|Réessayer|Ouvrir la maintenance/i }).waitFor({ timeout: 155000 });
    assert.match(await message.innerText(), /Récepteur réglé.*[1-9]\d* satellite/);
    await p.locator('[data-reglage="retour"]:visible').waitFor();
    assert.deepEqual(posts, [
      ["/api/settings/apply", 202], ["/api/maintenance/open", 200],
      ["/api/setup/receiver/configure", 200]
    ]);
    assert(await p.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
  } catch (e) {
    console.error((await p.locator("body").innerText()).slice(0, 900));
    throw e;
  } finally { await nav.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });

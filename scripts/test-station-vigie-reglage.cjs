// SPDX-License-Identifier: AGPL-3.0-or-later
// Service réel lancé par reglage_accueil.py sur boucle locale isolée, récepteur simulé.
"use strict";
const assert = require("node:assert/strict");
const { chromium } = require("playwright-core");
const port = Number(process.argv[2]);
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
    const b = p.locator("[data-utiliser]:visible");
    await b.waitFor({ timeout: 75000 });
    assert.equal(await b.innerText(), "Régler le récepteur");
    assert.deepEqual(posts, []);
    await b.click();
    const message = p.locator(".reglage-rx:visible");
    await message.filter({ hasText: /Récepteur réglé|entretien du récepteur/i }).waitFor({ timeout: 50000 });
    assert.match(await message.innerText(), /Récepteur réglé.*[1-9]\d* satellite/);
    await p.locator('[data-reglage="retour"]:visible').waitFor();
    assert.deepEqual(posts, [
      ["/api/settings/apply", 202], ["/api/maintenance/open", 200],
      ["/api/setup/receiver/configure", 200], ["/api/maintenance/close", 200]
    ]);
    assert(await p.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
  } catch (e) {
    console.error((await p.locator("body").innerText()).slice(0, 900));
    throw e;
  } finally { await nav.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });

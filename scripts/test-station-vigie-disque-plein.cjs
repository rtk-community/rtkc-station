// SPDX-License-Identifier: AGPL-3.0-or-later
// Lancé par connexion_pleine.py sur le disque temporaire plein.
const fs = require("node:fs");
const path = require("node:path");
const assert = require("node:assert/strict");
let chromium;
try { ({ chromium } = require("playwright")); } catch { ({ chromium } = require("playwright-core")); }

async function jouer() {
  const origine = process.argv[2];
  assert.match(origine, /^http:\/\/127\.0\.0\.1:\d+$/);
  const navigateur = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  try {
    const page = await navigateur.newPage({ viewport: { width: 1440, height: 980 } });
    const erreurs = [];
    page.on("pageerror", e => erreurs.push(e.message));
    await require("./vigie-ouvrir.cjs")(page);
    const reponse = await page.request.post(origine + "/api/login", {
      data: JSON.parse(fs.readFileSync(0, "utf8")), headers: { Origin: origine }
    });
    assert.equal(reponse.status(), 200);
    assert.equal((await reponse.json()).session_temporary, true);
    await page.goto(origine + "/vigie/systeme-disques.html");
    for (const lg of ["fr", "en"]) {
      const panneau = page.locator('[data-lang="' + lg + '"]');
      const avis = panneau.locator("[data-session-temporaire]");
      await avis.waitFor({ timeout: 10000 });
      assert.match(await avis.innerText(), lg === "fr" ? /valable jusqu’au redémarrage/ : /valid until the Station restarts/);
      assert.equal(await avis.locator("a").getAttribute("href"), "enregistrements.html#enr-jours");
      const choix = panneau.locator("#pleinChoix");
      await choix.waitFor({ timeout: 10000 });
      assert.equal(await choix.inputValue(), "effacer");
      assert.doesNotMatch(await panneau.locator("main").innerText(), /function\s*\(l, r\)/);
      assert(await panneau.locator("#seuilPlace").evaluate(e => e.readOnly));
      const note = panneau.locator("main p").filter({hasText: lg === "fr" ? "Ce choix reste valable" : "This choice only applies"});
      await note.waitFor({ timeout: 10000 });
      for (const [mode, width, height] of [["bureau",1440,980],["telephone",390,844]]) {
        await page.setViewportSize({width,height});
        for (const [nom, element] of [["connexion",avis],["choix",note]]) {
          await element.evaluate((e, haut) => {
            if (haut) window.scrollTo({top:0,behavior:"instant"});
            else e.scrollIntoView({block:"center",behavior:"instant"});
          }, nom === "connexion");
          assert(await element.isVisible());
          assert(await element.evaluate(e => e.getBoundingClientRect().right <= innerWidth + 1));
          if (process.env.ST_CAPTURES_PLEIN !== "essai") {
            const fichier = path.join(process.env.ST_CAPTURES_PLEIN, [nom,lg,mode].join("-")+".png");
            if (nom === "connexion") {
              const r = await avis.boundingBox();
              assert(r.x >= 12);
              await page.screenshot({path:fichier,clip:{x:0,y:0,width,height:Math.ceil(r.y+r.height+14)}});
            } else {
              await page.screenshot({path:fichier});
            }
          }
        }
      }
      if (lg === "fr") {
        await page.setViewportSize({width:1440,height:980});
        if (!(await panneau.locator("[data-act=en]").first().isVisible())) await panneau.locator("[data-act=menu]").first().click();
        await panneau.locator("[data-act=en]").first().click();
      }
    }
    assert.deepEqual(erreurs, []);
    console.log("Chromium, session et choix temporaires en français et anglais, bureau et téléphone");
  } finally { await navigateur.close(); }
}

jouer().catch(e => { console.error(e); process.exitCode = 1; });

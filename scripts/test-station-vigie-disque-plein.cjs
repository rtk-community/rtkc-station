// SPDX-License-Identifier: AGPL-3.0-or-later
// Lancé par connexion_pleine.py sur le disque temporaire. Modes : « plein » (disque plein, effacement choisi
// en mémoire), « revenu » (place revenue, session restée temporaire), « reprend » (pause choisie en mémoire
// alors que l'effacement est le réglage gardé).
const fs = require("node:fs");
const path = require("node:path");
const assert = require("node:assert/strict");
let chromium;
try { ({ chromium } = require("playwright")); } catch { ({ chromium } = require("playwright-core")); }

const TEXTES = {
  fr: {
    plein: "Le disque est plein. Il faudra vous reconnecter après un redémarrage de la Station. Libérer de la place",
    revenu: "Le disque était plein. Il faudra vous reconnecter après un redémarrage de la Station.",
    choix: "Ce choix reste valable jusqu’au redémarrage de la Station. Enregistrez-le à nouveau une fois la place libérée.",
    reprend: "Attention : si la Station redémarre avant, elle recommencera à effacer les plus anciens. Libérez de la place, puis enregistrez à nouveau.",
  },
  en: {
    plein: "The disk is full. You will need to sign in again after the Station restarts. Free up space",
    revenu: "The disk was full. You will need to sign in again after the Station restarts.",
    choix: "This choice only applies until the Station restarts. Save it again once space is available.",
    reprend: "Warning: if the Station restarts before then, it will start deleting the oldest days again. Free up space, then save again.",
  },
};

async function jouer() {
  const [origine, mode] = process.argv.slice(2);
  assert.match(origine, /^http:\/\/127\.0\.0\.1:\d+$/);
  assert(["plein", "revenu", "reprend"].includes(mode), "mode inconnu");
  const entree = JSON.parse(fs.readFileSync(0, "utf8"));
  const navigateur = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  try {
    const page = await navigateur.newPage({ viewport: { width: 1440, height: 980 } });
    const erreurs = [];
    page.on("pageerror", e => erreurs.push(e.message));
    await require("./vigie-ouvrir.cjs")(page);
    if (entree.cookie) {
      const [name, value] = entree.cookie.split(/=(.*)/s);
      await page.context().addCookies([{ name, value, url: origine }]);
    } else {
      const reponse = await page.request.post(origine + "/api/login", { data: entree, headers: { Origin: origine } });
      assert.equal(reponse.status(), 200);
      assert.equal((await reponse.json()).session_temporary, true);
    }
    await page.goto(origine + "/vigie/systeme-disques.html");
    const capturer = async (nom, lg, element, haut) => {
      for (const [format, width, height] of [["bureau", 1440, 980], ["telephone", 390, 844]]) {
        await page.setViewportSize({ width, height });
        await element.evaluate((e, enHaut) => {
          if (enHaut) window.scrollTo({ top: 0, behavior: "instant" });
          else e.scrollIntoView({ block: "center", behavior: "instant" });
        }, haut);
        assert(await element.isVisible());
        assert(await element.evaluate(e => e.getBoundingClientRect().right <= innerWidth + 1));
        if (process.env.ST_CAPTURES_PLEIN !== "essai") {
          await page.screenshot({ path: path.join(process.env.ST_CAPTURES_PLEIN, [nom, lg, format].join("-") + ".png") });
        }
      }
      await page.setViewportSize({ width: 1440, height: 980 });
    };
    for (const lg of ["fr", "en"]) {
      const panneau = page.locator('[data-lang="' + lg + '"]');
      const avis = panneau.locator("[data-session-temporaire]");
      await avis.waitFor({ timeout: 10000 });
      const banniere = mode === "revenu" ? "revenu" : "plein";
      assert.equal((await avis.innerText()).trim(), TEXTES[lg][banniere]);
      assert.equal(await avis.locator("a").count(), banniere === "plein" ? 1 : 0);
      // Même largeur que les cartes de la page.
      const bords = await avis.evaluate(e => {
        const carte = e.parentElement.querySelector("#pleinChoix").closest(".p");
        const a = e.getBoundingClientRect(), b = carte.getBoundingClientRect();
        return [a.left - b.left, a.right - b.right];
      });
      assert(bords.every(x => Math.abs(x) <= 2), "bandeau non aligné : " + bords);
      if (banniere === "plein") {
        assert.equal(await avis.locator("a").getAttribute("href"), "enregistrements.html#enr-jours");
      }
      await capturer("connexion-" + banniere, lg, avis, true);
      if (mode !== "revenu") {
        const choix = panneau.locator("#pleinChoix");
        assert.equal(await choix.inputValue(), mode === "plein" ? "effacer" : "pause");
        assert.doesNotMatch(await panneau.locator("main").innerText(), /function\s*\(l, r\)/);
        const ligne = panneau.locator("main p").filter({ hasText: TEXTES[lg][mode === "plein" ? "choix" : "reprend"] });
        await ligne.waitFor({ timeout: 10000 });
        if (mode === "plein") { assert(await panneau.locator("#seuilPlace").evaluate(e => e.readOnly)); }
        await capturer(mode === "plein" ? "choix" : "choix-reprend", lg, ligne, false);
        if (mode === "reprend") {
          await panneau.locator("[data-seuil]").click();
          const fenetre = page.getByRole("dialog").filter({ hasText: TEXTES[lg].reprend });
          await fenetre.waitFor({ timeout: 10000 });
          await capturer("choix-reprend-fenetre", lg, fenetre, false);
          await page.reload();
        }
      }
      if (lg === "fr") {
        await page.setViewportSize({ width: 1440, height: 980 });
        const panneauFr = page.locator('[data-lang="fr"]');
        await panneauFr.locator("[data-session-temporaire]").waitFor({ timeout: 10000 });
        if (!(await panneauFr.locator("[data-act=en]").first().isVisible())) await panneauFr.locator("[data-act=menu]").first().click();
        await panneauFr.locator("[data-act=en]").first().click();
      }
    }
    assert.deepEqual(erreurs, []);
    console.log("Chromium, mode " + mode + " : français et anglais, bureau et téléphone");
  } finally { await navigateur.close(); }
}

jouer().catch(e => { console.error(e); process.exitCode = 1; });

// SPDX-License-Identifier: AGPL-3.0-or-later
// La page dans un vrai Chromium (playwright-core). Lancé par essai.py --navigateur, dans l'espace « pc ».
//   node navigateur.cjs <adresse> <dossier des captures, ou -> <scénario : deux | une | aucune>
// Règle : aucun script du réseau exécuté, aucune erreur de page, aucune requête hors de 127.0.0.1.
"use strict";
const {chromium} = require(process.env.PLAYWRIGHT || "playwright-core");
const [, , url, images, scenario] = process.argv;
const exige = (x, m) => { if (!x) throw new Error(m); console.log("ok    page : " + m); };
(async () => {
  const nav = await chromium.launch({executablePath: process.env.CSP_CHROME, args: ["--no-sandbox", "--no-proxy-server"]});
  const pb = [], dehors = [];
  const ouvre = async (locale, colorScheme, largeur) => {
    const c = await nav.newContext({locale, colorScheme, viewport: {width: largeur, height: 760}, deviceScaleFactor: 2});
    const p = await c.newPage();
    p.on("dialog", d => { pb.push("boîte de dialogue : " + d.message()); d.dismiss(); });
    p.on("pageerror", e => pb.push(e.message));
    p.on("console", m => { if (m.type() === "error") pb.push(m.text()); });
    p.on("request", r => { if (!r.url().startsWith(url)) dehors.push(r.url()); });
    await p.goto(url);
    return p;
  };
  const photo = (p, nom) => images === "-" ? null : p.screenshot({path: `${images}/${nom}.png`, fullPage: true});
  const p = await ouvre("fr-FR", "light", 760);
  const etat = p.locator("#e"), sections = p.locator("section");
  /* Ordre d'arrivée des réponses : on désigne chaque Station par son adresse. */
  const nord = p.locator("section", {hasText: "192.168.77.20"}).first(), autre = p.locator("section", {hasText: "192.168.77.21"}).first();
  if (scenario === "deux") {
    await photo(p, "1-recherche");
    await p.waitForFunction(() => document.getElementById("p").hidden, null, {timeout: 60000});
    exige(await sections.count() === 2 && /^2 Stations/.test(await etat.textContent()), "deux Stations affichées");
    exige((await nord.locator("bdi").textContent()).includes("<img src=x onerror=alert(1)>") && await p.locator("img").count() === 0,
      "nom piégé affiché comme du texte");
    exige(await nord.locator("a.b").getAttribute("href") === "http://192.168.77.20:8080/", "bouton Ouvrir vers l'adresse trouvée");
    await nord.getByText("Mettre un raccourci").click();
    await nord.getByText("C’est fait").waitFor();
    await autre.getByText("Mettre un raccourci").click();
    await autre.getByText("Garder les deux").waitFor();
    await photo(p, "2-deux-stations-raccourci");
    await autre.getByText("Garder les deux").click();
    await autre.getByText("C’est fait").waitFor();
    exige(true, "raccourci, puis question et deuxième raccourci");
    await p.fill("#port", "70000"); await p.getByRole("button", {name: "Chercher à nouveau"}).click();
    exige(await p.locator("#pf").isVisible(), "port impossible expliqué");
    await p.fill("#port", "8099"); await p.getByRole("button", {name: "Chercher à nouveau"}).click();
    await p.locator("section", {hasText: "8099"}).waitFor({timeout: 60000});
    await p.waitForFunction(() => document.getElementById("p").hidden, null, {timeout: 60000});
    exige(await sections.count() === 3, "autre port : la Station du port 8099 apparaît");
    await p.reload(); await p.waitForTimeout(7000);
    exige(await sections.count() === 3, "page rechargée : le programme continue");
    /* La première page vient d'interroger : sa prochaine demande est dans 20 s. */
    await p.reload(); await p.waitForFunction(() => document.getElementById("p").hidden, null, {timeout: 60000});
    const second = await ouvre("fr-FR", "light", 760);
    await second.locator("section").first().waitFor();
    await second.close({runBeforeUnload: true}); await p.waitForTimeout(7000);
    exige(await p.evaluate(() => fetch("etat").then(r => r.ok, () => false)), "second onglet fermé : le premier répond toujours");
    await p.getByText("English").click();
    exige(/^3 Stations found/.test(await etat.textContent()) && await nord.getByText("Put a shortcut").count() === 1, "passage en anglais");
    const en = await ouvre("en-GB", "dark", 390);
    await en.locator("section").nth(2).waitFor();
    exige(await en.title() === "Find my Station" && await en.evaluate(() => document.documentElement.scrollWidth <= innerWidth), "navigateur anglais, petit écran : rien ne déborde");
    await photo(en, "3-anglais-sombre-petit-ecran");
    await en.context().close();
  } else if (scenario === "nom-pris") {
    await p.waitForFunction(() => document.getElementById("p").hidden, null, {timeout: 60000});
    await p.getByText("Mettre un raccourci").click();
    await p.getByText("Un autre fichier porte déjà ce nom").waitFor();
    await photo(p, "6-nom-deja-pris");
    await p.getByRole("button", {name: "Garder les deux"}).click();
    await p.getByText("C’est fait").waitFor();
    exige(true, "nom déjà pris : « Garder les deux »");
    /* Le programme ne répond plus (la demande n'aboutit pas), dit comme tel ; cette page n'est pas surveillée. */
    const c = await nav.newContext({locale: "fr-FR", viewport: {width: 760, height: 520}, deviceScaleFactor: 2});
    const seul = await c.newPage();
    await seul.goto(url);
    await seul.locator("section").first().waitFor();
    await seul.route(/\/creer\//, r => r.abort("connectionrefused"));
    await seul.getByText("Mettre un raccourci").click();
    await seul.locator("section p[role=status]").first().filter({hasText: /\S/}).waitFor();
    exige(await seul.locator("section p[role=status]").first().textContent() === "Le programme est arrêté. Relancez-le.",
      "programme arrêté : dit sur le bouton, pas un problème de droits");
    await photo(seul, "4b-programme-arrete");
    await c.close();
  } else if (scenario === "foule") {
    await p.waitForFunction(() => document.getElementById("p").hidden, null, {timeout: 90000});
    exige(await sections.count() === 16 && await p.locator("#trop").isVisible(), "plus de 16 Stations : la page le dit");
    await p.setViewportSize({width: 760, height: 620});
    if (images !== "-") await p.screenshot({path: `${images}/5-liste-limitee.png`});
  } else if (scenario === "inutilisable") {
    await p.waitForFunction(() => document.getElementById("p").hidden, null, {timeout: 60000});
    exige((await etat.textContent()).startsWith("Aucun réseau local utilisable trouvé"), "cartes inutilisables : dit comme tel");
    await photo(p, "2-aucun-reseau-utilisable");
  } else if (scenario === "une") {
    await p.setViewportSize({width: 760, height: 480});
    await p.waitForFunction(() => document.getElementById("p").hidden, null, {timeout: 60000});
    exige(await etat.textContent() === "Station trouvée." && await sections.count() === 1, "une Station");
    await photo(p, "5-une-station");
  } else {
    await p.waitForFunction(() => document.getElementById("p").hidden, null, {timeout: 60000});
    exige(await etat.textContent() === "Aucune Station trouvée." && await p.locator("#aide").isVisible(), "aucune Station : conseils affichés");
    exige((await p.locator("#aide").textContent()).includes("Sur Mac, acceptez l’accès au réseau local, puis « Chercher à nouveau »"), "conseil pour le Mac");
    await photo(p, "4-aucune-station");
  }
  exige(pb.length === 0, "aucune erreur ni code exécuté " + pb.join(" ; "));
  exige(dehors.length === 0, "aucune requête ailleurs " + dehors.join(" ; "));
  await p.goto("about:blank"); await p.waitForTimeout(500);
  await nav.close();
})().catch(e => { console.error("FAUX  page : " + e.message); process.exit(1); });

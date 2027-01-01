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
async function verifier(nav, lg, largeur, voletsFermes = false) {
  const p = await nav.newPage({ viewport: { width: largeur, height: 844 }, locale: lg });
  if (!voletsFermes) await require("./vigie-ouvrir.cjs")(p);
  p.setDefaultTimeout(5000);
  const erreurs = [], fr = lg === "fr", ecritures = [], essais = [], rapports = [];
  p.on("pageerror", e => erreurs.push(e.message));
  const cle = "ed25519:" + Buffer.alloc(32, 7).toString("base64");
  const q = { id: "base", enabled: true, inputs: [{ kind: "serial", device: "port-fictif", baud: 115200, label: "USB" }],
    outputs: [], station: { station_id: null, has_position: false }, msm_station_id: 0, secours: [], complete: [] };
  const set = { station: { name: "Essai", tagline: "Titre", update_signing_key: cle }, pipelines: [q], ports: [], copies: [], journal: [] };
  const api = {
    "/api/vigie/settings": { duree_jours: 30, journal_acces: false },
    "/api/osnma": { chains: [], settings: { actif: false, delai_s: 600, bloquer: false, alerte: false } },
    "/api/settings": set, "/api/login": { logged_in: true, local_access: true, configured: false },
    "/api/status": { name: "Essai", logged_in: true, local_access: true, now_ms: instant, pipelines: [{ id: "base", outputs: [] }] },
    "/api/vigie": { pipelines: [{ id: "base", label: "Récepteur" }], max_receivers: 4 },
    "/api/position": { pipelines: [{ id: "base", declared: false, llh: null }] }
  };
  const rapport = { service_name: "Essai", llh: [-45, -2, 20], arp_llh: [-45, -2, 21.25], point: "marker", frame: "ITRF2020",
    origin: "calcul", sigma_neu_m: [0.001, 0.002, 0.003], epoch: "2026.1", warnings: ["<signal>"] };
  let liberation, muet = false;
  if (voletsFermes) await p.clock.install();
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
      if (req.method() === "GET") return r.fulfill(muet ? { status: 503, body: "" } : { json: api[route] || {} });
      if (req.method() !== "POST") { erreurs.push(req.method()); return r.abort(); }
      const corps = req.postDataJSON();
      if (route === "/api/vigie/settings" || route === "/api/osnma/settings") {
        const cible = route === "/api/vigie/settings" ? api[route] : api["/api/osnma"].settings;
        if (route === "/api/osnma/settings" && corps.actif === true) {
          api["/api/osnma"].enabled = true;
          api["/api/osnma"].chains = [{ id: "base", label: "Base 1", state: "attente", blocking: { enabled: false } }];
        }
        return r.fulfill({ json: Object.assign(cible, corps) });
      }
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
        if (voletsFermes && corps.change.op === "caster_set" && (!corps.change.host || !corps.change.mountpoint)) {
          const error = !corps.change.host ? "Adresse du caster invalide" : "Point de montage invalide";
          return r.fulfill({ status: 422, json: { code: "settings_refused", error } });
        }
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
  async function annonce(texte) {
    const zone = $('[role="status"]').filter({ hasText: texte });
    await zone.waitFor({ state: "attached" });
    // Un texte présent dans le DOM ne suffit pas. Ne pas le faire défiler depuis le test.
    const vue = await zone.evaluate(el => {
      const b = el.getBoundingClientRect();
      const lu = document.elementFromPoint(b.x + b.width / 2, b.y + b.height / 2);
      return el.checkVisibility() && b.top >= 0 && b.bottom <= innerHeight && b.left >= 0 &&
        b.right <= innerWidth && el.contains(lu);
    });
    assert(vue, "annonce masquée ou hors de la fenêtre " + texte);
    await verifierVue();
  }
  async function montrer(champ) {
    if (!await champ.isVisible()) await champ.locator("xpath=ancestor::details[1]/summary").click();
  }
  try {
    if (voletsFermes) {
      await ouvrir("reglages.html#ajouter");
      await sortie("password").fill("essai");
      await $("[data-ra=sortie]").click();
      await annonce("Adresse du caster invalide");
      await sortie("host").fill("127.0.0.1");
      await $("[data-ra=sortie]").click();
      await annonce("Point de montage invalide");
      assert.equal(await sortie("host").inputValue(), "127.0.0.1");
      assert.equal(await sortie("password").inputValue(), "essai");
      await sortie("mountpoint").fill("ESSAI");
      await sortie("password").fill("");
      await $("[data-ra=sortie]").click();
      await annonce(fr ? /mot de passe de la source/ : /source password/);
      await sortie("password").fill("essai");
      assert.equal(ecritures.filter(c => c.host && c.mountpoint).length, 0, "rien n’est envoyé sans mot de passe");
      await appliquer($("[data-ra=sortie]"));
      await annonce(fr ? /Enregistré/ : /Saved/);
      const attente = $("[data-redemarrage]");
      assert.match(await attente.innerText(), /10 s/);
      const relire = async (ms, panne) => {
        muet = panne;
        const n = await p.evaluate(() => Vigie.rendus.faits + Vigie.rendus.sautes);
        const [rep] = await Promise.all([p.waitForResponse(r => r.url().endsWith("/api/status")), p.clock.fastForward(ms)]);
        assert.equal(rep.status(), panne ? 503 : 200);
        await rep.finished();
        await p.waitForFunction(n => Vigie.rendus.faits + Vigie.rendus.sautes > n, n);
      };
      await relire(2700, true);
      await relire(7000, true);
      assert.equal(await $(".relire-station").count(), 0, "pas de fausse panne pendant la relance");
      await annonce(fr ? /Station redémarre/ : /Station is restarting/);
      // Après la relance, le caster tout juste enregistré fait partie des réglages.
      q.outputs = [{ index: 0, enabled: true, host: "127.0.0.1", port: 2101, mountpoint: "ESSAI", kind: "ntrip" }];
      await relire(2500, false);
      await attente.waitFor({ state: "detached" });
      await annonce(fr ? /Enregistré/ : /Saved/);
      assert.equal(await $("[data-ra=ajouter]").count(), 1);
      const retourBarre = $(".save [data-retour-reglage]");
      assert.match(await retourBarre.innerText(), /ESSAI.*R1/);
      await montrer($("[data-sortie]"));
      await $("[data-sortie]").click();
      assert.match(await $(".save").innerText(), fr ? /1 changement non enregistré/ : /1 unsaved change/);
      assert.equal(await retourBarre.innerText(), "", "la modification efface l’annonce de l’enregistrement précédent");
      await $("[data-sortie]").click();
      assert.equal(await retourBarre.innerText(), "", "l’ancienne annonce ne revient pas après annulation");
      await ouvrir("reglages.html#ajouter");
      const formulaire = $("[data-form=sortie]");
      assert.match(await formulaire.innerText(), fr ? /Ajouter un caster/ : /Add a caster/);
      assert.equal(await $("[data-ra=ajouter]").count(), 0, "pas de second bouton");
      assert.deepEqual(await formulaire.locator("input:visible,select:visible").evaluateAll(els => els.map(el => el.dataset.f)),
        ["host", "port", "mountpoint", "user", "password"]);
      assert.equal(await formulaire.locator("details").count(), 1);
      await formulaire.getByText("Options", { exact: true }).click();
      for (const cle of ["tls", "version", "name", "antenna", "rtcm-1005", "rtcm-1077"]) assert(await sortie(cle).isVisible(), cle);
      await verifierVue();
      await $("[data-ra=fermer-sortie]").click();
      assert.equal(await formulaire.count(), 0);
      assert(await $("[data-ra=ajouter]").isVisible());
      await ouvrir("reglages.html");
      await montrer($("[data-sortie]"));
      await $("[data-sortie]").click();
      assert.equal((await appliquer($("[data-ra=enregistrer]"))).enabled, false);
      await annonce(fr ? /Enregistré/ : /Saved/);
      await relire(31000, true);
      await $(".relire-station").waitFor();
      assert.equal(await attente.count(), 0, "la panne réelle reste signalée");
      muet = false;
      for (const [page, k, valeur] of [["reglages-donnees.html", "d:duree_jours", "48"], ["osnma.html", "o:delai_s", "900"]]) {
        await ouvrir(page);
        const champ = $('[data-k="' + k + '"]');
        await montrer(champ);
        await champ.fill(valeur);
        await champ.blur();
        await $("[data-ra=enregistrer]").click();
        await annonce(fr ? "Enregistré." : "Saved.");
        assert.equal(await $("summary").filter({ hasText: /^Message$/ }).count(), 0);
      }
      // À l’activation d’OSNMA, une nouvelle carte s’intercale au-dessus du message.
      // Vérifier la visibilité après la relecture, sans faire défiler la page depuis l’essai.
      const actif = $('[data-sw="actif"]');
      await montrer(actif);
      await actif.click();
      await $("[data-ra=enregistrer]").click();
      await $("summary").filter({ hasText: fr ? /Blocage en cours/ : /Blocking in progress/ }).waitFor();
      await annonce(fr ? "Enregistré." : "Saved.");
      assert.equal(await actif.getAttribute("aria-checked"), "true");
      console.log("ok    " + lg + " " + largeur + " px · annonces visibles sans ouvrir les autres volets");
      return;
    }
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
    // Chaque conseil du rapport s’affiche dans la langue de la page. Les phrases viennent du programme : une
    // phrase ajoutée ou changée là-bas sans sa traduction fait échouer ce contrôle.
    const source = fs.readFileSync(path.resolve(__dirname, "../c_port/station/src/st_position_report.c"), "utf8");
    const phrases = [...source.matchAll(/warn_c\(p,\s*((?:"[^"\n]*"\s*)+)\)/g)].map(m => m[1].replace(/"\s*"/g, "").trim().slice(1, -1));
    assert.equal(phrases.length, 6, "conseils sans valeur");
    const morceaux = [...source.matchAll(/ge_ds_cat\(&(?:w|p->convention),\s*((?:"[^"\n]*"\s*)+)\)/g)].map(m => m[1].replace(/"\s*"/g, "").trim().slice(1, -1));
    const suite = (debut, ...valeurs) => {
      let k = morceaux.indexOf(debut), t = "";
      assert(k >= 0, debut);
      for (const v of valeurs) t += morceaux[k++] + v;
      return t + (morceaux[k] || "");
    };
    phrases.push(suite("repère ", "ITRF2020 <b>"), suite("les coordonnées cartésiennes et géographiques du rapport diffèrent de ", "0.12"),
      suite("hauteur d'antenne ", "1.2500"));
    const calibree = "Calcul fait avec l'antenne calibrée « ", i = morceaux.indexOf(calibree), j = morceaux.lastIndexOf(calibree);
    const conventions = [suite("Calcul fait avec l'antenne « ", "ADVNULLANTENNA"),
      morceaux[i] + "TRM59800.00" + morceaux[i + 1] + "1.2500" + morceaux[i + 2] + "1.2500" + morceaux[i + 3],
      morceaux[j] + "TRM59800.00" + morceaux[j + 1], morceaux.find(x => x.startsWith("Antenne et hauteur du calcul inconnues"))];
    for (const convention of conventions) {
      Object.assign(rapport, { convention, warnings: phrases });
      await $("#pf-cancel").click();
      await $("#pf-read").click();
      await $("#pf-resultat").waitFor();
      const paragraphes = await $("#pf-resultat p").allTextContents();
      assert.equal(paragraphes.length, phrases.length + 1);
      if (fr) assert.deepEqual(paragraphes, [convention, ...phrases]);
      else {
        for (const x of paragraphes) assert.doesNotMatch(x, /[éèêàç«»]| (?:le|la|du|de|une|non) |\$\d/, x);
        assert(paragraphes.some(x => x.startsWith("Frame ITRF2020 <b>: the Centipede network expects RGF93")));
        assert(paragraphes.some(x => x.includes("differ by 0.12 m")) && paragraphes.some(x => x.includes("height of 1.2500 m with")));
        for (const valeur of ["ADVNULLANTENNA", "TRM59800.00"]) if (convention.includes(valeur)) assert(paragraphes[0].includes(valeur));
      }
      await verifierVue();
    }
    delete rapport.convention;
    rapport.warnings = ["<signal>"];
    await $("#pf-cancel").click();
    await $("#pf-read").click();
    await $("#pf-resultat").waitFor();
    await verifierVue();
    assert.equal(await $("#pf-use, #pf-frame, #pf-origin").count(), 0, "une seule saisie de position");
    assert.equal(await pos("lat").inputValue(), fr ? "-45,000000000" : "-45.000000000");
    assert.equal(await pos("frame").inputValue(), "ITRF2020");
    assert.equal(await pos("origin").inputValue(), "calcul");
    assert(await $("#pf-resultat > div > span:first-child").evaluateAll(labels =>
      labels.length > 3 && labels.every(el => el.getBoundingClientRect().height < 26)), "libellés entiers");
    await $("#pf-cancel").click();
    assert.equal(await $("#pf-resultat").count(), 0);
    assert.equal(await pos("lat").inputValue(), "");
    await $("#pf-read").click();
    await $("#pf-resultat").waitFor();
    await pos("frame").fill("ITRF2014");
    await pos("origin").fill("rapport modifié");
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

    // ADVNULLANTENNA avec une position déclarée : accepté, la page dit ce qui part sans centre de phase L1.
    const station = q.station, note = $("[data-note-nulle]"), deja = ecritures.length;
    for (const pco of [null, [0, 0, 90]]) {
      q.station = { ...station, has_position: true, pco_l1_neu_mm: pco };
      await ouvrir("reglages.html#ajouter");
      for (const [k, v] of Object.entries({ host: "127.0.0.1", mountpoint: "ESSAI", password: "essai" })) await sortie(k).fill(v);
      await montrer(sortie("antenna"));
      if (!pco) assert(await note.isHidden(), "antenne déclarée : pas de note");
      await sortie("antenna").selectOption("null");
      if (pco) assert.equal(await note.count(), 0, "centre de phase connu : pas de note");
      else assert.match(await note.innerText(), fr ? /Choix habituel de Centipède/ : /Usual choice for Centipède/);
      assert.equal((await appliquer($("[data-ra=sortie]"))).antenna, "null");
    }
    q.station = station;
    ecritures.length = deja;

    const base = api["/api/position"].pipelines[0], flux = api["/api/status"].pipelines[0];
    const avertissement = $('[data-form="sortie"] [data-position-caster]');
    for (const type of [1005, 1006]) {
      flux.types = { [type]: { count: 1 } };
      await ouvrir("reglages.html#ajouter");
      assert.match(await avertissement.innerText(), fr ? /Position approximative/ : /Approximate position/);
      assert.equal(await avertissement.locator("a").getAttribute("href"), "#position");
    }
    base.declared = true;
    await ouvrir("reglages.html#ajouter");
    assert.equal(await avertissement.count(), 0, "position déclarée");
    base.declared = false;
    flux.types = { 1005: { count: 0 } };
    await ouvrir("reglages.html#ajouter");
    assert.match(await avertissement.innerText(), fr ? /position de la base manque/ : /base position is missing/);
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
    set.journal = Array.from({ length: 32 }, (_, i) => ({ at_utc: i === 31 ? "" : "2026-12-26T14:00:00Z", what: "Changement-" + String(i).padStart(2, "0") }));
    set.journal.splice(30, 0, { at_utc: "2026-12-26T14:00:00Z", what: "premier récepteur détecté (rtcm, 115200 bauds) : chaîne base ajoutée (série port simulé à 115200 bauds)" });
    await ouvrir("reglages.html#enregistrement");
    const dernier = await $(".save").innerText();
    assert.match(dernier, fr ? /Rien à enregistrer/ : /Nothing to save/);
    assert.match(dernier, /Changement-31 \(—\)/);
    assert.doesNotMatch(dernier, /Changement-00|Invalid Date/);
    for (const [k,v] of Object.entries({ format: "3.04", period: "daily", interval_s: "30" }))
      assert.equal(await $('[data-k="base:' + k + '"]').inputValue(), v);
    await $("[data-ra=preparerEnreg]").click();
    const rec = await appliquer($("[data-ra=enregistrer]"));
    assert.deepEqual([rec.op, rec.version, rec.period, rec.interval_s], ["recording_set", "3.04", "daily", 30]);
    await ouvrir("reglages-avance.html");
    const journal = await principal.innerText();
    assert.deepEqual(journal.match(/Changement-\d\d/g), set.journal.slice(-30).reverse().map(x => x.what).filter(s => s.startsWith("Changement-")));
    assert.match(journal, fr ? /Premier récepteur ajouté automatiquement/ : /First receiver added automatically/);
    assert.doesNotMatch(journal, /rtcm, 115200 bauds|chaîne base ajoutée/);
    assert(!journal.includes("Invalid Date"));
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

    const archive = { pipeline: q.id, index: 0, kind: "rinex", days: [], size: 0 };
    api["/api/config"] = { pipeline: [{ id: q.id, output: [rec] }] };
    api["/api/records"] = { partial: false, recordings: [archive] };
    await ouvrir("enregistrements.html");
    assert.match(await principal.innerText(), fr ? /minuit UTC/ : /midnight UTC/);
    const hier = new Date(Date.now() - 86400e3);
    const jour = hier.toISOString().slice(0, 10).replaceAll("-", "");
    archive.days = [{ day: jour, files: [{ name: "hier.rnx", modified_utc: hier.toISOString(), size: 43000 }] }];
    await ouvrir("enregistrements.html");
    assert.equal(await $("#enr-periode").inputValue(), "1");
    assert.match(await $("tr[data-ligne]").innerText(), /hier\.rnx/);
    await $("#enr-periode").selectOption("0");
    assert.equal(await $("tr[data-ligne]").count(), 0, "hier doit disparaître");
    api["/api/records"].recordings = [];
    await ouvrir("enregistrements.html");
    assert.equal(await $('a[href="reglages.html#enregistrement"]').first().isVisible(), true);
    flux.types = { 1077: { count: 18 }, 1097: { count: 19 } };
    for (const sorties of [[{ kind: "ntrip", state: "connected", bytes_sent: 1200, index: 0 }], []]) {
      flux.outputs = sorties;
      await ouvrir("etat-ciel.html");
      const ciel = await principal.innerText();
      assert.match(ciel, fr ? /Messages RTCM observés sur cette chaîne/ : /RTCM messages observed on this chain/);
      assert.match(ciel, /1077[\s\S]*1097/);
      await ouvrir("flux.html");
      const messages = $("section.p.c5");
      assert.equal(await messages.locator("h2").innerText(), fr ? "Messages RTCM observés par récepteur" : "RTCM messages observed per receiver");
      assert.equal(await messages.locator('a[href="etat-liaisons.html"]').isVisible(), true);
      await verifierVue();
    }
    for (const nom of ["status", "vigie", "settings"]) api["/api/" + nom].pipelines = [];
    await ouvrir("enregistrements.html");
    assert.match(await principal.innerText(), fr ? /Aucun récepteur pour l'instant/ : /No receiver yet/);
    assert.equal(await $('a[href^="reglages.html"]').count(), 0);
    api["/api/vigie/rovers"] = { local_casters: 0, rovers: [] };
    await ouvrir("etat-liaisons.html");
    assert.match(await principal.innerText(), fr ? /Rien de réglé/ : /Nothing configured/);
    assert.equal(await $('a[href="reglages.html"]').count(), 0, "pas de lien d’activation sans récepteur");
    await verifierVue();
    console.log("ok    " + lg + " " + largeur + " px · rapport, identifiant, caster, nom masqué, clé, journal et fichiers");
  } catch (e) { throw Error([lg, largeur, p.url(), erreurs, e.stack].join(" · ")); }
  finally { liberation(); await p.close(); }
}
(async () => {
  const nav = await chromium.launch({ executablePath: process.env.CSP_CHROME || undefined });
  try {
    for (const lg of ["fr", "en"]) for (const largeur of [390, 1440]) await verifier(nav, lg, largeur, true);
    for (const lg of ["fr", "en"]) for (const largeur of [390, 1440]) await verifier(nav, lg, largeur);
  } finally { await nav.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });

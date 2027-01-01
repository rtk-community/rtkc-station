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
  const reglages = { pipelines: [], ports: [], station: {} }, position = { precise: true, pipelines: [] };
  const api = {
    "/api/vigie": vigie, "/api/status": etat, "/api/settings": reglages, "/api/position": position,
    "/api/agents": { diagnoses: [] }, "/api/login": { logged_in: true, configured: true, has_session: true },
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
  return { api, etat, vigie, reglages, position, recevoir, ecritures: [], controles: [], moyennes: 0 };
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
        if (s.coupure && route === "/api/status") return r.abort();
        if (route === "/api/vigie/hub/moyenne") s.moyennes++;
        if (route === "/api/records/check") s.controles.push(Object.fromEntries(url.searchParams));
        return r.fulfill({ json: s.api[route] || {} });
      }
      s.ecritures.push([route, req.postDataJSON()]);
      if (req.method() !== "POST") { erreurs.push(req.method()); return r.abort(); }
      const login = s.api["/api/login"];
      if (route === "/api/login/setup") {
        login.configured = login.has_session = true;
        return r.fulfill({ json: { ok: true } });
      }
      if (!login.has_session && (route === "/api/maintenance/open" || route.startsWith("/api/setup/receiver/"))) {
        return r.fulfill({ status: 401, json: { code: "session_required", error: "mot de passe demandé" } });
      }
      if (route === "/api/vigie/demarrage/masquer") {
        s.vigie.demarrage.masque = true;
        return r.fulfill({ json: { masque: true } });
      }
      if (route === "/api/settings/apply" || route === "/api/vigie/settings/apply") {
        return r.fulfill({ status: 202, json: { applied: true, restart_in_s: 2 } });
      }
      if (route === "/api/maintenance/open") {
        const { pipeline, input } = req.postDataJSON();
        const q = s.reglages.pipelines.find(x => x.id === pipeline);
        return r.fulfill({ json: { token: "maintenance-simulee", pipeline, input_index: input, input: s.ouverture || q.inputs[input] } });
      }
      if (route === "/api/maintenance/close") return r.fulfill({ json: { closed: true } });
      if (route === "/api/setup/receiver/configure" || route === "/api/setup/receiver/restore") {
        if (req.headers()["x-setup-code"] !== "maintenance-simulee") erreurs.push("code de maintenance absent");
        const reponse = s.commandes && s.commandes.shift();
        if (!reponse) { erreurs.push("commande non attendue"); return r.abort(); }
        if (reponse.coupure) return r.abort();
        if (reponse.code === "receiver_changed") s.vigie.receiver_pending = [];
        const status = ["baud_found", "receiver_changed"].includes(reponse.code) ? 409 :
          reponse.code === "login_refused_mosaic" ? 403 : reponse.code ? 422 : 200;
        return r.fulfill({ status, json: reponse });
      }
      if (route === "/api/pairing/poll" && s.demandeTerminee) {
        s.etat.hubs[0].state = "ok";
        s.api["/api/vigie/reglages"].pairing.flow = null;
        return r.fulfill({ status: 404, json: { code: "no_pairing", error: "aucune demande" } });
      }
      if (route === "/api/pairing/poll") return r.fulfill({ json: s.api["/api/vigie/reglages"].pairing.flow });
      if (route === "/api/pairing/cancel") return r.fulfill({ json: { state: "cancelled" } });
      if (route === "/api/pairing/start") return r.fulfill({ status: 422, json: { code: "pipeline_invalid", error: "Essai refusé" } });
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
    // Port silencieux, même en USB natif. Aucun essai avant l’accord et aucune vitesse à deviner.
    s.vigie.detectes = [{ path: "/dev/serial/by-id/usb-u-blox_F9P_123456-if00", state: "not_gnss",
      observations: false, reason: "nothing", baud: null }];
    await ouvrir("accueil.html");
    assert.deepEqual(s.ecritures, []);
    await principal.locator("[data-utiliser]").click();
    assert.equal(await principal.locator("#reglage-choix").count(), 0, "aucune question de vitesse sur un port muet");
    await principal.locator("[data-relance]").waitFor();
    assert.deepEqual(s.ecritures, [["/api/settings/apply", { change: {
      op: "receiver_add", input: { kind: "serial", device: s.vigie.detectes[0].path, baud: 115200 }, rinex: true
    } }]]);
    s = simuler();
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
    // Le redémarrage peut ne jamais avoir livré l’état bref « added ».
    s.coupure = true;
    await relire();
    assert.match(await principal.innerText(), fr ? /La Station redémarre/ : /Station is restarting/);
    assert.doesNotMatch(await principal.innerText(), /Wi-Fi|injoignable|unreachable/i);
    s.coupure = false;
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
      assert.match(choix ? await utiliser.getAttribute("title") : await liste.innerText(), message);
      if (choix) {
        if (motif === "nothing") {
          assert.doesNotMatch(await principal.innerText(), /Récepteur trouvé|Receiver found/);
          assert.match(await liste.innerText(), fr ? /Si c'est votre récepteur/ : /If this is your receiver/);
        } else assert.match(await liste.innerText(), fr ? /Récepteur trouvé, il reste à le régler/ : /Receiver found, ready to configure/);
        assert.equal(await utiliser.innerText(), fr ? "Régler le récepteur" : "Configure receiver");
        assert.doesNotMatch(await principal.innerText(), /Branchez|Plug in/);
      }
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
    assert.match(await liste.innerText(), fr ? /Rien n'est envoyé tant/ : /Nothing is sent until/);
    await neutre();
    const jour = { name: "BASE00FRA_R_20263600000_01D_30S_MO.rnx.gz", size: 34567, epochs: 420, expected_epochs: 2880, complete: false };
    const clos = { name: "BASE00FRA_R_20263590000_01D_30S_MO.rnx.gz", size: 84567, epochs: 2735, expected_epochs: 2880, complete: false };
    const captation = { pipeline: "base", kind: "rinex", index: 0, days: [{ day: "20261226", files: [jour] }] };
    s.api["/api/records"] = { recordings: [captation] };
    const pret = liste.locator("a[download]");
    assert.doesNotMatch(await liste.innerText(), /1 satellites/);
    // Période encore ouverte, sans fichier journalier. Les époques d’un autre récepteur ne comptent pas.
    captation.days[0].files = [];
    s.vigie.recording_days = [
      { pipeline: "autre", index: 0, start_ms: instant - 3600000, epochs: 120 },
      { pipeline: "base", index: 0, start_ms: instant - 12600000, epochs: 420 }
    ];
    await relire();
    assert.match(await liste.innerText(), fr ? /Enregistrement en cours pour le calcul de la position : 3,5 h/ :
      /Recording for the position computation: 3\.5 of 24 h/);
    assert.match(await liste.innerText(), fr ? /3,5 h sur 24 depuis le dernier démarrage du service/ :
      /3\.5 of 24 h since the last service restart/);
    assert.doesNotMatch(await liste.innerText(), /Fichier complet attendu|Full file expected/);
    // À 23 h 58, les mesures prises avant la relance restent dans le tampon mais pas dans le compteur.
    s.etat.now_ms = Date.parse("2026-12-26T23:58:00Z");
    s.etat.uptime_s = 16;
    s.vigie.recording_days[1].epochs = 1;
    await relire();
    assert.match(await liste.innerText(), fr ? /moins de 0,1 h sur 24/ : /less than 0\.1 of 24 h/);
    assert.equal(await pret.count(), 0);
    assert.deepEqual(s.controles, []);
    assert.doesNotMatch(await liste.innerText(), /28 décembre|28 December|Fichier complet attendu|Full file expected/);
    s.etat.now_ms = instant;
    delete s.etat.uptime_s;
    delete s.vigie.recording_days;
    captation.days[0].files = [jour];
    await relire();
    assert.match(await liste.innerText(), fr ? /3,5 h sur 24/ : /3\.5 of 24 h/, "420 époques à 30 s, indépendamment de l’heure");
    Object.assign(jour, { epochs: 2880, complete: true });
    await relire();
    assert.equal(await pret.count(), 0, "jour UTC non terminé");
    captation.days.push({ day: "20261225", files: [clos] });
    await relire();
    assert.equal(await pret.count(), 0);
    assert.match(await liste.innerText(), fr ? /n’est pas complète.*22,8 h/ : /incomplete.*22\.8 h/);
    assert.doesNotMatch(await liste.innerText(), /coupures|gaps/);
    Object.assign(clos, { epochs: 2736, complete: true });
    await relire();
    await pret.waitFor();
    assert.deepEqual(await pret.evaluate(x => Object.fromEntries(new URL(x.href).searchParams)), {
      pipeline: "base", index: "0", path: "20261225/" + clos.name
    });
    assert.match(await liste.innerText(), fr ? /Coller le rapport/ : /Paste the report/);
    assert.match(await liste.innerText(), fr ?
      /Fichier de 24\u00a0h prêt\. Faites-le calculer par un service de calcul, puis collez ici son rapport\./ :
      /24-hour file ready\. Have it processed by a computation service, then paste its report here\./);
    assert.equal(await liste.locator('a[href="reglages.html#position"]').innerText(), fr ? "Coller le rapport" : "Paste the report");
    const ign = liste.locator('a[href="https://rgp.ign.fr/"]');
    assert.equal(await ign.innerText(), fr ? "Voir si le calcul de l’IGN est ouvert" : "See if the IGN service (France) is open");
    assert.equal(await ign.getAttribute("target"), "_blank");
    assert.equal(await ign.getAttribute("rel"), "noopener noreferrer");
    assert.equal(await liste.locator('a[href*="calcul_online"]').count(), 0, "aucun lien vers la page fermée");
    // Sans hub : seulement le fichier. Avec un hub qui sait calculer la moyenne : le hub d’abord.
    const versHub = liste.locator('a[href="etat-position.html#moyenne-r1"]');
    const voirDemande = liste.locator('a[href="etat-position.html#demande-r1"]');
    assert.equal(await versHub.count(), 0, "sans hub");
    assert.equal(s.moyennes, 0, "sans hub, aucune lecture");
    const lien = { pipeline: "autre", state: "ok", linked: true, known: true, busy: false, request: null, error: null, http: null };
    s.etat.hubs = [{ pipeline: "base", state: "ok" }];
    s.api["/api/vigie/hub/moyenne"] = { links: [lien] };
    const minute = async () => {
      await p.clock.setFixedTime(new Date(await p.evaluate(() => Date.now()) + 61000));
      await relire();
    };
    await relire();
    assert.equal(await versHub.count(), 0, "hub d’un autre récepteur");
    lien.pipeline = "base";
    for (const [cas, champs] of [
      ["liaison coupée", { linked: false }],
      ["hub pas encore interrogé", { linked: true, known: false, busy: true }],
      ["hub sans cette fonction", { error: "introuvable", http: 404 }],
      ["accès non accordé par le hub", { known: true, busy: false, error: "portée absente", http: 403 }]
    ]) {
      Object.assign(lien, champs);
      await minute();
      assert.equal(await versHub.count(), 0, cas);
      assert.equal(await pret.count(), 1, cas);
    }
    // Une réponse du hub vaut une minute.
    const lectures = s.moyennes;
    await relire();
    await relire();
    assert.equal(s.moyennes, lectures, "hub relu une fois par minute au plus");
    Object.assign(lien, { error: null, http: null });
    await minute();
    assert.equal(s.moyennes, lectures + 1);
    assert.equal(await versHub.innerText(), fr ? "Demander une nouvelle moyenne au hub" : "Ask the hub for a new average");
    assert.match(await liste.innerText(), fr ? /Son opérateur doit donner son accord/ : /Its operator must approve/);
    assert.equal(await versHub.evaluate((x, autre) => !!(x.compareDocumentPosition(document.querySelector(autre)) &
      Node.DOCUMENT_POSITION_FOLLOWING), '[data-lang="' + lg + '"] main .demarrage a[download]'), true, "le hub avant le fichier");
    assert.equal(await ign.count() + await pret.count(), 2, "le fichier reste proposé");
    await verifierVue();
    for (const [etat, texte, demander] of [
      ["pending", fr ? /attend l’accord de son opérateur/ : /waiting for the hub operator’s approval/, 0],
      ["accepted", fr ? /acceptée par l’opérateur du hub/ : /accepted by the hub operator/, 0],
      ["refused", fr ? /a refusé la dernière demande/ : /refused the last request/, 1]
    ]) {
      lien.request = { state: etat };
      await minute();
      assert.match(await liste.innerText(), texte);
      assert.equal(await versHub.count(), demander, etat);
      assert.equal(await voirDemande.count(), 1, etat);
      await verifierVue();
    }
    // Pendant que la Station relit le hub, elle rend l’état d’avant : il est remplacé au relevé suivant.
    Object.assign(lien, { request: { state: "accepted" }, busy: true });
    await minute();
    Object.assign(lien, { request: { state: "refused" }, busy: false });
    const avant = s.moyennes;
    await relire();
    assert.match(await liste.innerText(), fr ? /a refusé la dernière demande/ : /refused the last request/, "état à jour au relevé suivant");
    await relire();
    await relire();
    assert.equal(s.moyennes, avant + 1, "état à jour gardé une minute");
    // Moyenne acceptée : sa date, puis une nouvelle demande possible une fois les 24 h passées.
    const accepteeIlYA = async heures => {
      const le = await p.evaluate(() => Date.now()) + 61000 - heures * 3600000;
      lien.request = { state: "accepted", decided_at_utc: new Date(le).toISOString() };
      await minute();
      const jourDit = new Date(le).toLocaleDateString(fr ? "fr-FR" : "en-GB",
        { timeZone: "Europe/Paris", day: "numeric", month: "short", year: "numeric" });
      assert((await liste.innerText()).includes((fr ? "acceptée par l’opérateur du hub le " : "accepted by the hub operator on ") + jourDit));
    };
    await accepteeIlYA(23);
    assert.match(await liste.innerText(), fr ? /la position calculée après 24\u00a0h/ : /the computed position after 24\u00a0h/);
    assert.equal(await versHub.count(), 0, "levé en cours");
    await accepteeIlYA(25);
    assert.doesNotMatch(await liste.innerText(), /après 24|after 24/);
    assert.equal(await versHub.count(), 1, "levé terminé");
    await verifierVue();
    // Sans connexion : le lien mène d’abord à la connexion, puis revient à la demande.
    s.position.precise = false;
    lien.request = { state: "refused", refusal_reason: null };
    await minute();
    assert.equal(await versHub.count(), 0, "visiteur");
    const entrer = liste.locator('a[href="connexion.html?retour=etat-position.html%23moyenne-r1"]');
    assert.equal(await entrer.innerText(), fr ? "Se connecter pour demander une moyenne au hub" : "Sign in to ask the hub for an average");
    await verifierVue();
    // « Voir la demande » ouvre le bon volet et y mène, sans autre geste.
    const demande = principal.locator("#demande-r1"), voletDemande = p.locator(".voile [role=dialog]");
    const voirLa = async () => {
      await voirDemande.click();
      vue = "etat-position.html#demande-r1";
      await demande.waitFor();
      assert.match(await demande.innerText(), fr ? /Refusée par l'opérateur du hub/ : /Refused by the hub operator/);
      assert.equal(await demande.evaluate(x => {
        const c = x.getBoundingClientRect();
        return x.querySelector("details").open && c.top >= 0 && c.top < innerHeight;
      }), true, "volet ouvert et visible");
      assert.equal(await voletDemande.count(), 0);
      await verifierVue();
    };
    await voirLa();
    assert.match(await demande.innerText(), fr ? /affiché une fois connecté/ : /shown once signed in/);
    await p.goto(origine + "/vigie/etat-position.html#moyenne-r1");
    await p.reload();
    await voletDemande.waitFor();
    assert.equal(await voletDemande.locator('a[href="connexion.html?retour=etat-position.html%23moyenne-r1"]').count(), 1, "lien de connexion");
    s.position.precise = true;
    lien.request.refusal_reason = "Mât à vérifier d’abord";
    await ouvrir("accueil.html");
    await voirLa();
    assert.match(await demande.innerText(), /Mât à vérifier d’abord/);
    // Première position : l’antenne n’est pas annoncée comme déplacée.
    await ouvrir("accueil.html");
    await versHub.click();
    vue = "etat-position.html#moyenne-r1";
    await voletDemande.waitFor();
    assert.equal(await voletDemande.locator("#moy-motif").inputValue(), "other");
    assert.match(await voletDemande.innerText(), fr ? /pour calculer la position de l'antenne/ : /to compute the position of the antenna/);
    assert.doesNotMatch(await voletDemande.locator("p").allInnerTexts().then(x => x.join(" ")), /déplacée|moved/);
    await verifierVue();
    s.position.pipelines[0].declared = true;
    await p.reload();
    await voletDemande.waitFor();
    assert.equal(await voletDemande.locator("#moy-motif").inputValue(), "antenna_moved");
    assert.match(await voletDemande.innerText(), fr ? /modifiée ou déplacée/ : /changed or moved/);
    s.position.pipelines[0].declared = false;
    await ouvrir("accueil.html");
    delete s.etat.hubs;
    await relire();
    assert.equal(await versHub.count() + await voirDemande.count(), 0, "hub retiré");
    await p.clock.setFixedTime(new Date(instant));
    assert.deepEqual(s.ecritures, []);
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
    assert.equal(await liste.locator("dt").first().locator("svg").count(), 0);
    assert.doesNotMatch(await principal.innerText(), /point de montage sans|mountpoint no mountpoint/);
    await neutre();
    rx.inputs[0].state = "receiving";
    rx.outputs.push({ kind: "ntrip", label: "caster.example:2101/BASE", state: "error", index: 1 });
    await relire();
    assert.equal(await accueil.count(), 0);
    assert(await principal.locator(".reponse-err [data-relancer]").isVisible(), "une vraie panne est signalée");
    assert.match(await liste.innerText(), /caster\.example:2101 \/ BASE/);
    assert.doesNotMatch(await liste.innerText(), /Rien n'est envoyé tant|Nothing is sent until/);
    rx.outputs[1].state = "connected";
    await relire();
    assert.doesNotMatch(await liste.innerText(), /Rien n'est envoyé tant|Nothing is sent until/);
    const avertissement = principal.locator("section.reponse-warn");
    assert.match(await avertissement.innerText(), fr ? /position de la base manque/i : /base position is missing/i);
    assert.equal(await avertissement.locator('a[href="reglages.html#position"]').count(), 1);
    for (const type of ["1005", "1006"]) {
      rx.types = { [type]: { count: 1 } };
      await relire();
      assert.match(await avertissement.innerText(), fr ? /Position approximative.*plusieurs mètres/ : /Approximate position.*several metres/);
      assert.doesNotMatch(await avertissement.innerText(), /les rovers reçoivent|rovers are getting/);
      assert.equal(await principal.locator("section.reponse-ok").count(), 0);
    }
    s.position.pipelines[0].declared = true;
    await relire();
    assert.equal(await principal.locator("section.reponse-ok").count(), 1);
    rx.outputs[1].state = "error";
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
    // Le premier ajout à la main demande lui aussi le fichier quotidien.
    s.reglages.ports = [{ path: a.path, label: "Port choisi" }];
    await ouvrir("reglages-station.html#ajout-recepteur");
    const premierAjout = p.waitForResponse(r => r.url().endsWith("/api/settings/apply"));
    await ajout.locator('[data-ra="rxAjout"]').click();
    await premierAjout;
    assert.equal(s.ecritures[0][1].change.rinex, true);
    assert.equal(s.ecritures[0][1].change.input.device, a.path);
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
    const panneau = principal.locator(".reglage-rx"), messageRx = panneau.locator("p");
    const debutRx = panneau.locator('[data-reglage="commencer"]'), continuer = panneau.locator('[data-reglage="continuer"]');
    const retour = panneau.locator('[data-reglage="retour"]');
    const voie = { kind: "serial", device: a.path, baud: 57600 };
    const chemins = () => s.ecritures.map(x => x[0]);
    const ajoutRx = "/api/settings/apply", ouverture = "/api/maintenance/open", fermeture = "/api/maintenance/close";
    const configurer = "/api/setup/receiver/configure", restaurer = "/api/setup/receiver/restore";
    const okRx = { completed: true, persist: true, verification: { ok: true } };
    const double = bouton => bouton.evaluate(x => { x.click(); x.click(); });
    function installer() {
      const base = s.recevoir();
      base.inputs = [{ state: "silent" }];
      base.sky = [];
      base.obs = { satellites: {}, latency_ms: null };
      s.reglages.pipelines = [{ id: "base", inputs: [{ ...voie }], outputs: [{ kind: "rinex" }] }];
      s.vigie.detectes = [];
      return base;
    }
    function detecter(baud, reason) {
      s = simuler();
      s.vigie.detectes = [{ path: a.path, state: reason === "nothing" ? "not_gnss" : "to_configure", reason, observations: false, baud }];
    }
    // Débit inconnu. Modifier la Station uniquement après identification du débit réel.
    const rapide = { pipeline: "base", input: 0, quick: true };
    const initiale = { ...voie, baud: 115200 };
    detecter(null, "nmea_only");
    await ouvrir("accueil.html");
    assert.deepEqual(s.ecritures, []);
    assert.match(await liste.innerText(), fr ? /y compris une position fixe/ : /including a fixed position/);
    await double(utiliser);
    await principal.locator("[data-relance]").waitFor();
    assert.deepEqual(s.ecritures, [[ajoutRx, { change: { op: "receiver_add", input: initiale, rinex: true } }]]);
    await relire();
    assert.equal(s.ecritures.length, 1, "aucun second ajout avant la relance");
    s.commandes = [{ code: "baud_found", baud: voie.baud, model: "unicore_um980" }, { code: "unknown_model" }];
    installer();
    s.reglages.pipelines[0].inputs[0] = initiale;
    await relire();
    await principal.locator("[data-relance]").waitFor();
    await relire();
    assert.deepEqual(s.ecritures.slice(1), [[ouverture, rapide], [configurer, { input: initiale, confirm: true }],
      [ajoutRx, { change: { op: "input_baud", pipeline: "base", index: 0, baud: voie.baud } }]]);
    s.coupure = true;
    await relire();
    assert.match(await principal.locator("[data-relance]").innerText(), fr ? /Réglage en cours/ : /Configuring receiver/);
    assert.deepEqual(chemins(), [ajoutRx, ouverture, configurer, ajoutRx]);
    s.coupure = false;
    s.reglages.pipelines[0].inputs[0] = voie;
    await relire();
    await panneau.locator("[role=alert]").waitFor();
    assert.match(await messageRx.innerText(), fr ? /non pris en charge/ : /not supported/);
    assert.deepEqual(chemins(), [ajoutRx, ouverture, configurer, ajoutRx, ouverture, configurer]);
    await relire();
    assert.equal(s.ecritures.length, 6, "aucune reprise automatique après une erreur");
    const guide = panneau.locator("details[data-guide-rtcm]");
    assert.equal(await guide.count(), 1, "guide RTCM 3 proposé pour un modèle inconnu");
    const titreGuide = guide.locator("summary");
    assert.equal(await titreGuide.innerText(), fr ? "Autre récepteur en RTCM 3" : "Other RTCM 3 receiver");
    await titreGuide.focus();
    await p.keyboard.press("Enter");
    await guide.locator("ol").waitFor();
    assert.match(await messageRx.innerText(), /RTCM 3/);
    await relire();
    const aide = await guide.locator("ol").innerText();
    for (const mot of ["1005", "1006", "1074", "1077", "115200", "1033", "position",
      fr ? "Liaisons" : "Links"]) assert.ok(aide.includes(mot), mot);
    assert.ok(await guide.locator("ol").isVisible(), "le relevé conserve le guide ouvert");
    assert.ok(await guide.evaluate(el => el.querySelector("ol").getBoundingClientRect().top -
      el.querySelector("summary").getBoundingClientRect().bottom >= 6), "le contour de focus laisse la liste lisible");
    assert.ok(await guide.evaluate(el => el.scrollWidth <= el.clientWidth &&
      el.getBoundingClientRect().right <= innerWidth), "le guide tient à l’écran");
    if (process.env.CAPTURES_GUIDE_RTCM) {
      await panneau.screenshot({path: path.join(process.env.CAPTURES_GUIDE_RTCM, lg + "-" + largeur + ".png")});
    }
    await titreGuide.click();
    await guide.locator("ol").waitFor({state: "hidden"});
    assert.equal(s.ecritures.length, 6, "ouvrir et refermer le guide ne modifie aucun réglage");
    await panneau.locator('a[href="systeme-entretien.html?recepteur=base#mopen"]').click();
    await p.waitForURL("**/systeme-entretien.html?recepteur=base#mopen");
    await principal.locator("#mopen").waitFor();
    assert.equal(await principal.locator("#mpipe").inputValue(), "base");
    assert(await principal.locator("#mopen").evaluate(x => x === document.activeElement));
    assert.equal(s.ecritures.length, 6, "aucune commande depuis le lien d’entretien");
    await verifierVue();

    // Débit connu et aucun message : un seul clic jusqu’à la vérification, malgré la relance.
    detecter(voie.baud, "nothing");
    await ouvrir("accueil.html");
    assert.deepEqual(s.ecritures, []);
    await double(utiliser);
    await principal.locator("[data-relance]").waitFor();
    assert.deepEqual(s.ecritures, [[ajoutRx, { change: { op: "receiver_add", input: voie, rinex: true } }]]);
    const baseInstallee = installer();
    s.vigie.demarrage.masque = true;
    s.commandes = [{ ...okRx, model: "ublox_f9p", backup: "avant", satellites: 1 }, { completed: true, conform: true }];
    await relire();
    await retour.waitFor();
    assert.equal(await messageRx.innerText(), fr ? "Récepteur réglé : 1 satellite" : "Receiver configured: 1 satellite");
    assert.doesNotMatch(await accueil.innerText(), /panne|faulty/);
    assert.match(await accueil.innerText(), fr ? /Récepteur réglé/ : /Receiver configured/);
    assert.deepEqual(s.ecritures, [
      [ajoutRx, { change: { op: "receiver_add", input: voie, rinex: true } }],
      [ouverture, rapide], [configurer, { input: voie, confirm: true }]
    ]);
    baseInstallee.inputs[0].state = "receiving";
    baseInstallee.sky = [{ sat: "G03", cnr: { L1: 41 } }, { sat: "E19", cnr: { E1: 39 } }];
    await relire();
    assert.equal(await messageRx.innerText(), fr ? "Récepteur réglé : 2 satellites" : "Receiver configured: 2 satellites");
    assert.equal(await liste.count(), 0, "résultat visible même après masquage de la liste");
    await verifierVue();
    baseInstallee.inputs[0].state = "silent";
    baseInstallee.sky = [];
    await double(retour);
    await messageRx.filter({ hasText: fr ? /rétablis/ : /restored/ }).waitFor();
    assert.deepEqual(s.ecritures.slice(3), [[ouverture, rapide],
      [restaurer, { input: voie, backup: "avant", confirm: true, persist: true }], [fermeture, { token: "maintenance-simulee" }]]);
    await relire();
    assert.doesNotMatch(await accueil.innerText(), /câble|cable|faulty/);
    assert.equal(s.ecritures.length, 6, "aucune répétition");

    // Sans mot de passe choisi : la page le propose au clic, avant tout changement. Renoncer ne change rien.
    detecter(voie.baud, "nothing");
    s.api["/api/login"] = { logged_in: true, configured: false, has_session: false, setup_allowed: true };
    await ouvrir("accueil.html");
    const fenetre = p.locator("#sm-dlg");
    assert.equal(await fenetre.count(), 0);
    await double(utiliser);
    await fenetre.waitFor();
    assert.match(await fenetre.innerText(), fr ? /Choisir un mot de passe[\s\S]*Cette action est protégée/ :
      /Choose a password[\s\S]*This action is protected/);
    await p.locator("#sm-plus-tard").click();
    await fenetre.waitFor({ state: "detached" });
    assert.equal(await principal.locator("[role=alert],[data-relance]").count(), 0);
    assert.equal(await utiliser.isEnabled(), true);
    assert.deepEqual(s.ecritures, []);
    const choisir = async () => {
      await fenetre.waitFor();
      await p.locator("#sm-mdp1").fill("exemple-local-2026");
      await p.locator("#sm-mdp2").fill("exemple-local-2026");
      await p.locator("#sm-go").click();
      await fenetre.waitFor({ state: "detached" });
    };
    await utiliser.click();
    await choisir();
    await principal.locator("[data-relance]").waitFor();
    assert.deepEqual(chemins(), ["/api/login/setup", ajoutRx]);
    installer();
    s.commandes = [{ ...okRx, model: "ublox_f9p", satellites: 5 }];
    await relire();
    await messageRx.filter({ hasText: /5 satellites/ }).waitFor();
    assert.deepEqual(chemins(), ["/api/login/setup", ajoutRx, ouverture, configurer], "mot de passe demandé une seule fois");
    // Récepteur déjà dans les réglages : même demande, avant la mise en pause de sa lecture.
    s = simuler();
    installer();
    s.api["/api/login"] = { logged_in: true, configured: false, has_session: false, setup_allowed: true };
    await ouvrir("accueil.html");
    await debutRx.click();
    await fenetre.waitFor();
    await p.locator("#sm-plus-tard").click();
    await debutRx.waitFor();
    assert.deepEqual(s.ecritures, []);
    s.commandes = [{ ...okRx, model: "ublox_f9p", satellites: 5 }];
    await debutRx.click();
    await choisir();
    await messageRx.filter({ hasText: /5 satellites/ }).waitFor();
    assert.deepEqual(chemins(), ["/api/login/setup", ouverture, configurer]);
    await verifierVue();

    // Une arrivée de mesures entre l’ajout et la relance interdit même l’ouverture de la maintenance.
    detecter(voie.baud, "no_observations");
    await ouvrir("accueil.html");
    await utiliser.click();
    await principal.locator("[data-relance]").waitFor();
    const actif = installer();
    actif.obs.satellites = { GPS: 6 };
    await relire();
    await messageRx.filter({ hasText: fr ? /déjà des mesures/ : /already sending/ }).waitFor();
    assert.deepEqual(chemins(), [ajoutRx]);
    await p.reload();
    await principal.locator("h1").first().waitFor();
    assert.equal(await debutRx.count(), 0, "aucune proposition sur un récepteur déjà réglé");
    assert.deepEqual(chemins(), [ajoutRx]);

    // Une coupure après envoi ne fait pas perdre l’enregistrement en attente.
    s.vigie.receiver_pending = [{ pipeline: "base", index: 0, model: "unicore_um980", baud: voie.baud }];
    await p.reload();
    const sauvegarder = panneau.locator('[data-reglage="enregistrer"]');
    await sauvegarder.waitFor();
    assert.equal(await debutRx.count(), 0);
    assert.deepEqual(chemins(), [ajoutRx]);
    s.commandes = [{ completed: true, persist: true, satellites: 6 }];
    await double(sauvegarder);
    await messageRx.filter({ hasText: /6 satellites/ }).waitFor();
    assert.deepEqual(s.ecritures.slice(1), [[ouverture, rapide], [configurer, { input: voie, confirm: true, save_only: true }]]);
    s.vigie.receiver_pending = [];
    await p.reload();
    await principal.locator("h1").first().waitFor();
    assert.equal(await sauvegarder.count() + await debutRx.count(), 0);
    assert.deepEqual(chemins(), [ajoutRx, ouverture, configurer]);

    // Même chemin et même débit, mais le service n’a pas confirmé le récepteur ou ses réglages.
    s = simuler();
    const autreAppareil = installer();
    autreAppareil.obs.satellites = { GPS: 7 };
    s.vigie.receiver_pending = [{ pipeline: "base", index: 0, model: "ublox_f9p", baud: voie.baud }];
    s.commandes = [{ code: "receiver_changed" }];
    await ouvrir("accueil.html");
    await double(sauvegarder);
    await panneau.locator("[role=alert]").waitFor();
    assert.match(await messageRx.innerText(), fr ? /Récepteur ou réglages non confirmés.*Rien n’a été enregistré/ :
      /Receiver or settings not verified.*Nothing was saved/);
    await relire();
    assert.equal(await panneau.locator("button").count(), 0, "aucun nouvel essai ni retour aux réglages de l’ancien appareil");
    assert.deepEqual(s.ecritures, [[ouverture, rapide], [configurer, { input: voie, confirm: true, save_only: true }]]);
    await p.reload();
    await principal.locator("h1").first().waitFor();
    assert.equal(await sauvegarder.count() + await debutRx.count() + await retour.count(), 0);
    assert.deepEqual(chemins(), [ouverture, configurer]);

    // Une entrée de secours qui ne fournit pas de mesures reste réglable,
    // même si le premier récepteur de cette chaîne en produit.
    s = simuler();
    const primaire = installer();
    primaire.inputs = [{ state: "receiving", bytes: 8900 }, { state: "connecting", bytes: 1200 }];
    primaire.active_input = 0;
    primaire.types = { "1077": { count: 25 } };
    s.reglages.pipelines[0].inputs.push({ ...voie, device: "/dev/serial/by-id/usb-secours-if00" });
    s.vigie.receiver_inputs = [true, false].map((observations, index) => ({ pipeline: "base", index, data: true, observations }));
    await ouvrir("accueil.html");
    assert.equal(await debutRx.count(), 1);
    assert.deepEqual(chemins(), []);

    // Deux ports silencieux du même mosaic, et un autre appareil. Aucun envoi sans accord.
    s = simuler();
    s.vigie.detectes = ["Septentrio_mosaic_3081234-if02", "Septentrio_mosaic_3081234-if04", "Sonoff_Zigbee_24982-if00"].map(id =>
      ({ path: "/dev/serial/by-id/usb-" + id, state: "not_gnss", reason: "nothing", baud: null, observations: false }));
    await ouvrir("accueil.html");
    assert.equal(await utiliser.count(), 2);
    assert.doesNotMatch(await principal.innerText(), /Récepteur trouvé|Receiver found/);
    assert.deepEqual(chemins(), []);
    await verifierVue();

    // Station déjà réglée ou en diffusion, et vérification de la cible après ouverture.
    s = simuler();
    const sansMesures = installer();
    sansMesures.outputs.push({ kind: "ntrip", state: "connected" });
    await ouvrir("accueil.html");
    assert.equal(await debutRx.count(), 1);
    sansMesures.outputs.pop();
    s.vigie.demarrage = null;
    await relire();
    assert.equal(await debutRx.count(), 1);
    sansMesures.inputs[0].state = "maintenance";
    await relire();
    assert.equal(await debutRx.count(), 0);
    assert.match(await principal.innerText(), fr ? /Réglage en cours/ : /Configuring receiver/);
    assert.doesNotMatch(await principal.innerText(), /câble|cable|faulty/);
    sansMesures.inputs[0].state = "absent";
    s.vigie.demarrage = { masque: true };
    await relire();
    assert.equal(await debutRx.count(), 0, "une entrée absente ne peut pas être réglée");
    assert.deepEqual(s.ecritures, []);
    assert.doesNotMatch(await principal.innerText(), fr ? /Récepteur trouvé/ : /Receiver found/);
    assert.match(await accueil.innerText(), fr ? /câble/ : /cable/);
    // La vérification de cible reste testée sur un appareil présent et silencieux.
    sansMesures.inputs[0].state = "silent";
    await relire();
    assert.equal(await debutRx.count(), 1);
    s.ouverture = { ...voie, device: "/dev/autre" };
    await debutRx.click();
    await panneau.locator("[role=alert]").waitFor();
    assert.deepEqual(chemins(), [ouverture, fermeture]);

    // Une identification qui change à nouveau ne peut pas boucler.
    s = simuler();
    installer();
    s.commandes = [{ code: "baud_found", baud: 115200, model: "unicore_um980" }, { code: "baud_found", baud: 38400, model: "unicore_um980" }];
    await ouvrir("accueil.html");
    await debutRx.click();
    await principal.locator("[data-relance]").waitFor();
    s.reglages.pipelines[0].inputs[0] = initiale;
    await relire();
    await panneau.locator("[role=alert]").waitFor();
    assert.deepEqual(chemins(), [ouverture, configurer, ajoutRx, ouverture, configurer]);

    // Port absent après restauration. Le premier choix remplace l’entrée sans toucher aux autres réglages.
    s = simuler();
    const restauree = installer();
    s.vigie.demarrage = null;
    restauree.inputs[0].state = "absent";
    s.vigie.detectes = [b];
    await ouvrir("accueil.html");
    assert.deepEqual(chemins(), []);
    const remplacer = principal.locator("[data-remplacer]");
    assert.match(await remplacer.innerText(), fr ? /Utiliser ce récepteur pour base/ : /Use this receiver for base/);
    assert.equal(await debutRx.count(), 0);
    assert.equal(await principal.locator('.proposition a[href*="#ajout-recepteur"]').count(), 0,
      "un remplacement ne crée pas de deuxième récepteur");
    await double(remplacer);
    await principal.locator("[data-action-station][role=status]").filter({ hasText: /redémarre|restarting/ }).waitFor();
    assert.deepEqual(s.ecritures, [["/api/vigie/settings/apply", { changes: [
      { op: "input_set", pipeline: "base", index: 0, device: b.path },
      { op: "input_baud", pipeline: "base", index: 0, baud: b.baud }
    ] }]]);
    // Le port de remplacement ne fournit que du NMEA. Hors première installation il n’a pas de « reason ».
    const nouveau = { kind: "serial", device: b.path, baud: 115200 };
    for (const mesuresAuRetour of [false, true]) {
      s = simuler();
      const ancienne = installer();
      ancienne.inputs[0].state = "absent";
      s.vigie.demarrage = null;
      s.vigie.detectes = [{ state: "to_configure", path: nouveau.device, format: "nmea", baud: nouveau.baud, observations: false }];
      await ouvrir("accueil.html");
      assert.deepEqual(chemins(), []);
      assert.equal(await debutRx.count(), 0);
      assert.equal(await remplacer.count(), 1);
      assert.equal(await principal.locator(".proposition button,.proposition a").count(), 1);
      assert.match(await remplacer.innerText(), fr ? /régler.*base/i : /configure.*base/i);
      assert.match(await principal.locator(".proposition").innerText(), fr ? /y compris une position fixe/ : /including a fixed position/);
      await verifierVue();
      await double(remplacer);
      await principal.locator("[data-relance]").waitFor();
      const adopter = ["/api/vigie/settings/apply", { changes: [
        { op: "input_set", pipeline: "base", index: 0, device: nouveau.device },
        { op: "input_baud", pipeline: "base", index: 0, baud: nouveau.baud }
      ] }];
      await relire();
      assert.deepEqual(s.ecritures, [adopter], "aucune commande sur le port absent");
      s.coupure = true;
      await relire();
      s.coupure = false;
      s.vigie.detectes = [];
      s.reglages.pipelines[0].inputs[0] = nouveau;
      ancienne.inputs[0] = { state: "connecting", bytes: 580 };
      s.vigie.receiver_inputs = [{ pipeline: "base", index: 0, data: true, observations: mesuresAuRetour }];
      s.commandes = [{ ...okRx, model: "ublox_f9p", satellites: 8 }];
      await relire();
      await messageRx.filter({ hasText: mesuresAuRetour ? (fr ? /déjà des mesures/ : /already sending/) : /8 satellites/ }).waitFor();
      await relire();
      assert.deepEqual(s.ecritures, mesuresAuRetour ? [adopter] : [adopter, [ouverture, rapide],
        [configurer, { input: nouveau, confirm: true }]]);
    }
    // Port remplacé mais non reconnu, hors première installation donc sans « reason ». Aucune vitesse
    // connue : 115200. Les mesures trouvées à une autre vitesse suffisent, sans modèle.
    s = simuler();
    const perdue = installer();
    perdue.inputs[0].state = "absent";
    s.vigie.demarrage = null;
    s.vigie.detectes = ["02", "04"].map(n => ({ state: "not_gnss", format: null, baud: null, observations: false,
      path: "/dev/serial/by-id/usb-1a86_USB_Serial-if" + n }));
    await ouvrir("accueil.html");
    assert.deepEqual(chemins(), []);
    await remplacer.first().waitFor();
    assert.equal(await remplacer.count(), 1, "deux interfaces d’un même appareil ne font qu’un choix");
    assert.match(await principal.locator(".proposition").innerText(), fr ?
      /Appareil branché, aucune donnée\. Si c'est votre récepteur :\s+Utiliser et régler ce récepteur pour base/ :
      /Device connected, no data\. If this is your receiver:\s+Use and configure this receiver for base/);
    await verifierVue();
    await double(remplacer);
    await principal.locator("[data-relance]").waitFor();
    const branche = { kind: "serial", device: s.vigie.detectes[0].path, baud: 115200 };
    const adopte = ["/api/vigie/settings/apply", { changes: [
      { op: "input_set", pipeline: "base", index: 0, device: branche.device },
      { op: "input_baud", pipeline: "base", index: 0, baud: 115200 }] }];
    s.vigie.detectes = [];
    s.reglages.pipelines[0].inputs[0] = branche;
    perdue.inputs[0] = { state: "silent", bytes: 0 };
    s.commandes = [{ code: "baud_found", baud: 460800, model: null }];
    await relire();
    await principal.locator("[data-relance]").waitFor();
    assert.deepEqual(s.ecritures, [adopte, [ouverture, rapide], [configurer, { input: branche, confirm: true }],
      [ajoutRx, { change: { op: "input_baud", pipeline: "base", index: 0, baud: 460800 } }]]);
    s.reglages.pipelines[0].inputs[0] = { ...branche, baud: 460800 };
    perdue.inputs[0] = { state: "receiving", bytes: 5800 };
    perdue.obs.satellites = { GPS: 6 };
    await relire();
    await messageRx.filter({ hasText: fr ? /déjà des mesures/ : /already sending/ }).waitFor();
    assert.equal(s.ecritures.length, 4, "aucune commande à un récepteur qui envoie ses mesures");
    // Le port de la chaîne est là : un autre appareil muet ne concerne plus l’Accueil.
    s = simuler();
    s.recevoir();
    s.vigie.demarrage = null;
    s.vigie.detectes = [{ state: "not_gnss", path: branche.device, baud: 9600, observations: false }];
    await ouvrir("accueil.html");
    assert.equal(await remplacer.count(), 0);
    // Le hub en panne est nommé dans Liaisons, sans mettre en cause la Station.
    s.etat.hub = { state: "error", url: "https://hub.example", last_error: null };
    await relire();
    const pastilleHub = principal.getByText(fr ? "Injoignable" : "Unreachable", { exact: true });
    assert.equal(await pastilleHub.count(), 1, "hub en panne");
    assert.equal(await principal.getByText(/Station injoignable|Station unreachable/).count(), 0);
    s.coupure = true;
    await relire();
    await principal.getByText(fr ? "Station injoignable" : "Station unreachable", { exact: true }).first().waitFor();
    s.coupure = false;
    // Sortie coupée par réglage. Elle seule peut être rallumée par son bouton.
    s = simuler();
    const eteinte = s.recevoir();
    eteinte.outputs.push({ kind: "ntrip", state: "disabled", enabled: false, index: 1 });
    await ouvrir("accueil.html");
    assert.equal(await principal.locator(".reponse-err,[data-relancer]").count(), 0);
    assert.match(await principal.innerText(), fr ? /coupé dans les réglages/ : /turned off in settings/);
    await neutre();
    await double(principal.locator("[data-rallumer]"));
    await principal.locator("[data-action-station][role=status]").filter({ hasText: /redémarre|restarting/ }).waitFor();
    assert.deepEqual(s.ecritures, [[ajoutRx, { change: { op: "output_enable", pipeline: "base", index: 1, enabled: true } }]]);
    // Un port puis un compte sont demandés uniquement à la réponse du mosaic.
    s = simuler();
    installer();
    s.commandes = [{ code: "port_required", model: "septentrio_mosaic" }, { unauthorized: true }, { code: "login_refused_mosaic" }, { ...okRx, model: "septentrio_mosaic", satellites: 12 }];
    await ouvrir("accueil.html");
    assert.equal(await panneau.locator("input,select").count(), 0);
    await double(debutRx);
    await panneau.locator("select").waitFor();
    assert.equal(await panneau.locator("input").count(), 0);
    await panneau.locator("select").selectOption("usb2");
    await relire();
    assert.equal(await panneau.locator("select").inputValue(), "usb2");
    await continuer.click();
    await panneau.locator("#reglage-user").fill("operateur-test");
    await panneau.locator("#reglage-mdp").fill("mot-factice");
    await relire();
    assert.equal(await panneau.locator("#reglage-user").inputValue(), "operateur-test");
    assert.equal(await panneau.locator("#reglage-mdp").inputValue(), "mot-factice");
    await verifierVue();
    await continuer.click();
    await messageRx.filter({ hasText: fr ? /mot de passe refusé/ : /password rejected/ }).waitFor();
    assert.equal(await panneau.locator("#reglage-user").inputValue(), "");
    assert.equal(await panneau.locator("#reglage-mdp").inputValue(), "");
    await panneau.locator("#reglage-user").fill("operateur-test");
    await panneau.locator("#reglage-mdp").fill("corrige-factice");
    await continuer.click();
    await messageRx.filter({ hasText: /12 satellites/ }).waitFor();
    assert.doesNotMatch(await messageRx.innerText(), /pas disponible|cannot be restored/);
    assert.deepEqual(chemins(), Array(4).fill([ouverture, configurer]).flat());
    assert.deepEqual(s.ecritures[3][1], { input: voie, confirm: true, port: "usb2" });
    assert.deepEqual(s.ecritures[5][1], { input: voie, confirm: true, port: "usb2", login: { user: "operateur-test", password: "mot-factice" } });
    assert.deepEqual(s.ecritures[7][1], { input: voie, confirm: true, port: "usb2", login: { user: "operateur-test", password: "corrige-factice" } });
    assert.doesNotMatch(await p.evaluate(() => JSON.stringify([localStorage, sessionStorage]) + document.body.innerHTML), /mot-factice|operateur-test|corrige-factice/);
    // Unicore utilise la valeur de port « usb » pour COM3, y compris sur l’UM982.
    for (const model of ["unicore_um980", "unicore_um982"]) {
      s = simuler();
      installer();
      s.commandes = [{ code: "port_required", model }, { ...okRx, model, satellites: 7 }];
      await ouvrir("accueil.html");
      await debutRx.click();
      await panneau.locator("select").selectOption({ label: "COM3" });
      await continuer.click();
      await messageRx.filter({ hasText: /7 satellites/ }).waitFor();
      assert.deepEqual(s.ecritures[3], [configurer, { input: voie, confirm: true, port: "usb" }]);
      assert.deepEqual(chemins(), [ouverture, configurer, ouverture, configurer]);
      await verifierVue();
    }
    for (const incident of [{ code: "no_measurements", backup: "avant" }, { code: "command_refused" }, { code: "receiver" },
      { code: "no_response" }, { code: "unknown_mode" }, { code: "slow_link" }, { code: "fixed_position" }, { code: "backup_failed" }, { code: "bad_profile" }, { code: "save_failed" }, { coupure: true }, { completed: true, persist: false }]) {
      s = simuler();
      installer();
      s.commandes = [incident];
      await ouvrir("accueil.html");
      await debutRx.click();
      await panneau.locator("[role=alert]").waitFor();
      assert.equal(await panneau.locator("a").count(), 1);
      assert.equal(await panneau.locator("button").count(), 1);
      const retry = panneau.locator('[data-reglage="reessayer"]');
      assert.equal(await retry.innerText(), fr ? "Réessayer" : "Retry");
      if (incident.code === "no_measurements") assert.match(await messageRx.innerText(), fr ? /antenne/ : /antenna/);
      if (incident.code === "slow_link") assert.match(await messageRx.innerText(), fr ? /trop lente.*USB/ : /too slow.*USB/);
      if (incident.code === "fixed_position") assert.match(await messageRx.innerText(), fr ? /position fixe/i : /fixed position/i);
      if (incident.code === "no_response") assert.match(await messageRx.innerText(), fr ? /alimentation/ : /power/);
      if (incident.code === "unknown_mode") {
        assert.equal(await messageRx.innerText(), fr ? "Mode du récepteur non reconnu. Aucun réglage envoyé." :
          "Receiver mode not recognised. No settings sent.");
        assert.equal(await panneau.locator('a[href="systeme-entretien.html?recepteur=base#mopen"]').count(), 1);
      }
      await relire();
      assert.deepEqual(chemins(), [ouverture, configurer], "fermeture assurée par le service, sans relance automatique");
      assert.doesNotMatch(await messageRx.innerText(), /Récepteur réglé|Receiver configured/);
      if (incident.code === "no_response" || incident.code === "no_measurements") {
        s.commandes.push({ ...okRx, satellites: 9 });
        await double(retry);
        await messageRx.filter({ hasText: /9 satellites/ }).waitFor();
        assert.deepEqual(chemins(), [ouverture, configurer, ouverture, configurer]);
      }
    }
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
    await principal.locator('[data-k="ap:host"]').fill("hub.example:8888");
    assert.equal(await principal.locator('[data-k="ap:port"]').count(), 0);
    await principal.locator('[data-ra="relier"]').click();
    const alerte = principal.locator("p[role=alert]");
    await alerte.waitFor();
    await relire();
    assert.match(await alerte.innerText(), fr ? /hub\.example:8888.*Essai refusé/ : /hub\.example:8888.*selected receiver/);
    if (!fr) assert.doesNotMatch(await alerte.innerText(), /Essai refusé/);
    assert.equal(s.ecritures.length, 1);
    await verifierVue();
    assert.deepEqual(s.ecritures[0], ["/api/pairing/start", {
      url: "https://hub.example:8888", pipeline: "base", pipelines: ["base"], replace: false
    }]);
    // Les états relus viennent de la Station. Aucun appel direct au hub depuis la page.
    s = simuler();
    s.recevoir();
    const flow = { state: "pending", legacy: false, verified: true, code: "K7Q2-9XMP", pipelines: ["base"],
      url: "https://hub.example:8888", poll_s: 3 };
    s.api["/api/vigie/reglages"] = { pairing: { flow } };
    await ouvrir("reglages-appairage.html");
    assert.match(await principal.innerText(), fr ? /Identité du hub vérifiée\./ : /Hub identity verified\./);
    assert.match(await principal.innerText(), fr ? /Vous pouvez fermer cette page/ : /You can close this page/);
    assert.doesNotMatch(await principal.innerHTML(), /K7Q2|9XMP|data-ra="chercher"|ap:port/);
    assert.deepEqual(s.ecritures, [["/api/pairing/poll", {}]]);
    await verifierVue();
    flow.state = "waiting";
    flow.message = "Synchronisation de l’horloge en cours.";
    await relire();
    assert.match(await principal.innerText(), fr ? /Synchronisation de l’horloge/ : /waiting to send the request/);
    if (!fr) assert.doesNotMatch(await principal.innerText(), /Synchronisation de l’horloge/);
    flow.message_code = "clock";
    await relire();
    assert.match(await principal.innerText(), fr ? /synchronisation de l’heure de la Station/ : /Station clock/);
    assert.doesNotMatch(await principal.innerText(), /Demande reçue|Request received/);
    flow.state = "confirming";
    flow.message_code = "confirming";
    await relire();
    assert.match(await principal.innerText(), fr ? /attend la confirmation/ : /waiting for confirmation/);
    assert.equal(await principal.locator('[data-ra="annuler"], [data-ra="relancer"]').count(), 0);
    assert.deepEqual(s.ecritures, Array(4).fill(["/api/pairing/poll", {}]));
    s.ecritures = [];
    flow.state = "refused";
    flow.decision = { reason: "<motif> & essai" };
    await relire();
    await relire();
    assert.match(await principal.innerText(), /<motif> & essai/);
    assert.equal(await principal.locator("motif").count(), 0);
    assert(await principal.locator('[data-ra="relancer"]').isVisible());
    assert.deepEqual(s.ecritures, [], "un refus met fin au suivi et à toute relance automatique");
    flow.state = "ca_changed";
    await relire();
    assert.match(await principal.innerText(), fr ? /autorité du hub a changé/ : /certificate authority has changed/);
    assert.equal(await principal.locator('[data-ra="relancer"], [data-ra="relier"]').count(), 0);
    const reset = principal.locator('[data-ra="confiance"]');
    const dialogues = [];
    p.once("dialog", async dialogue => { dialogues.push(dialogue.message()); await dialogue.dismiss(); });
    await reset.click();
    assert.match(dialogues[0], /hub\.example:8888/);
    assert.deepEqual(s.ecritures, [], "annuler ne change pas l’autorité");
    await verifierVue();
    p.once("dialog", async dialogue => { dialogues.push(dialogue.message()); await dialogue.accept(); });
    const reponse = p.waitForResponse(r => r.url().endsWith("/api/pairing/start"));
    await reset.click();
    assert.equal((await reponse).status(), 422);
    assert.equal(dialogues.length, 2);
    assert.deepEqual(s.ecritures, [
      ["/api/pairing/cancel", {}],
      ["/api/pairing/start", { url: flow.url, pipeline: "base", pipelines: ["base"], replace: false, reset_trust: true }]
    ]);
    await verifierVue();
    // Une ancienne URL enregistrée sans port reste sur 443. La réponse
    // du hub l'emporte sur la présence d'une liaison dans les réglages.
    s = simuler();
    const rxHub = s.recevoir();
    const ancienHub = { url: "https://hub.example", pipeline: "base" };
    rxHub.hub_link = ancienHub;
    s.etat.hubs = [{ ...ancienHub, state: "refused" }];
    const appairage = { hubs: [ancienHub], flow: null };
    s.api["/api/vigie/reglages"] = { pairing: appairage };
    await ouvrir("reglages-appairage.html");
    const acces = fr ? "Accès refusé par le hub" : "Access denied by the hub";
    const reprendre = fr ? "Relier de nouveau" : "Link again";
    assert.equal(await principal.locator(".ph.reponse-err [data-acces-refuse]").innerText(), acces);
    assert.doesNotMatch(await principal.innerText(), /Reliée\.|Linked\./);
    assert.equal((await principal.locator('[data-ra="refaire"]').innerText()).trim(), reprendre);
    const ligne = principal.locator("tbody tr").first();
    assert.match(await ligne.textContent(), new RegExp(acces));
    await verifierVue();
    p.once("dialog", async dialogue => { dialogues.push(dialogue.message()); await dialogue.accept(); });
    const essai443 = p.waitForResponse(r => r.url().endsWith("/api/pairing/start"));
    await principal.locator('[data-ra="refaire"]').click();
    assert.equal((await essai443).status(), 422);
    assert.match(dialogues.at(-1), /hub\.example:443/);
    assert.deepEqual(s.ecritures, [["/api/pairing/start", {
      url: "https://hub.example:443", pipeline: "base", pipelines: ["base"], replace: true
    }]]);
    s.ecritures = [];
    appairage.flow = { ...flow, url: ancienHub.url, automatic: true, state: "refused", decision: { reason: "refus du banc" } };
    await ouvrir("reglages-appairage.html");
    assert.equal(await principal.locator(".ph.reponse-err [data-acces-refuse]").innerText(), acces);
    assert.match(await principal.innerText(), /refus du banc/);
    assert.match(await principal.innerText(), fr ? /reprise automatique/ : /automatic retries/);
    assert.equal((await principal.locator('[data-ra="relancer"]').innerText()).trim(), reprendre);
    assert.equal(await principal.locator('[data-k="ap:host"]').inputValue(), "hub.example:443");
    p.once("dialog", async dialogue => { dialogues.push(dialogue.message()); await dialogue.dismiss(); });
    await principal.locator('[data-ra="annuler"]').click();
    assert.match(dialogues.at(-1), fr ? /reprise automatique/ : /automatic retries/);
    assert.deepEqual(s.ecritures, []);
    await verifierVue();
    appairage.flow.state = "waiting";
    appairage.flow.message_code = "receiver_absent";
    await relire();
    assert.match(await principal.innerText(), fr ? /Récepteur débranché, la demande reprendra à son retour/ : /Receiver disconnected/);
    assert.deepEqual(s.ecritures, [["/api/pairing/poll", {}]]);
    s.ecritures = [];
    s.demandeTerminee = true;
    await relire();
    assert.match(await principal.innerText(), fr ? /Reliée\./ : /Linked\./);
    assert.doesNotMatch(await principal.innerText(), /Accès refusé|Access denied|Liaison interrompue|Link interrupted/);
    assert.deepEqual(s.ecritures, [["/api/pairing/poll", {}]], "no_pairing ne déclenche aucun deuxième envoi");
    await verifierVue();
    // Deux récepteurs diffusent sur trois. Le dernier relevé est affiché à l’heure de Paris.
    s = simuler();
    s.vigie.demarrage = null;
    s.etat.pipelines = ["un", "deux", "exa3-um980"].map(id => ({
      id, inputs: [{ state: "receiving" }], outputs: [{ kind: "ntrip", state: "connected" }]
    }));
    s.vigie.pipelines = [{ id: "exa3-um980", mountpoint: "EXA2" }, { id: "un" }, { id: "deux" }];
    const arret = s.etat.pipelines[2];
    const entree = arret.inputs[0];
    Object.assign(entree, { state: "silent", label: "série /dev/ttyUSB0 à 115200 bauds",
      last_frame_ms: Date.parse("2026-12-26T07:15:00Z"), state_since_ms: Date.parse("2026-12-26T07:16:00Z") });
    await ouvrir("accueil.html");
    const phrase = principal.locator("section.reponse h1 + p");
    assert.equal(await phrase.innerText(), fr ?
      "exa3-um980 (EXA2) ne donne plus rien depuis 8 h 15 : vérifiez son câble USB." :
      "exa3-um980 (EXA2) has sent no data since 08:15 — check its USB cable.");
    assert.equal(await principal.locator("section.reponse .kpi").first().innerText(), "2");
    await verifierVue();
    entree.last_frame_ms = null;
    await relire();
    assert.doesNotMatch(await phrase.innerText(), /depuis|since/);
    // La donnée sans mesure n’est pas une panne de câble, même sur une ancienne installation avec caster.
    s.reglages.pipelines = [{ id: arret.id, inputs: [{ ...voie, kind: "tcp" }] }];
    entree.bytes = 7208;
    entree.state = "connecting";
    await relire();
    assert.equal(await debutRx.count(), 0, "pas de réglage sur une entrée réseau");
    s.reglages.pipelines[0].inputs[0] = voie;
    await relire();
    assert.equal(await debutRx.count(), 1);
    assert.match(await phrase.innerText(), fr ? /EXA2.*n’envoie pas de mesures/ : /EXA2.*not sending observations/);
    assert.doesNotMatch(await principal.innerText(), /câble|cable/);
    assert.deepEqual(chemins(), []);
    arret.types = { "1077": { count: 1 } };
    await relire();
    assert.equal(await debutRx.count(), 0);
    delete arret.types;
    entree.bytes = 0;
    entree.state = "silent";
    entree.state_since_ms = null;
    entree.label = "TCP 127.0.0.1:9";
    await relire();
    assert.equal(await phrase.innerText(), fr ?
      "exa3-um980 (EXA2) ne donne plus rien : vérifiez sa connexion." :
      "exa3-um980 (EXA2) has sent no data — check its connection.");
    entree.state = "receiving";
    arret.outputs[0].state = "error";
    await relire();
    assert.match(await phrase.innerText(), fr ? /vérifiez ses sorties/ : /check its outputs/);
    arret.outputs[0].state = "connected";
    await relire();
    assert.match(await phrase.innerText(), fr ? /Les 3 récepteurs envoient/ : /All 3 receivers are sending/);
    assert.deepEqual(s.ecritures, []);
    console.log("ok    " + lg + " " + largeur + " px · diffusion partielle, démarrage, choix, RINEX, débranchement, masquage, pages vides et message du hub");
  } catch (e) { throw Error([lg, largeur, vue, erreurs, e.stack].join(" · ")); }
  finally { await p.close(); }
}
(async () => {
  const nav = await chromium.launch({ executablePath: process.env.CSP_CHROME || undefined });
  try {
    for (const lg of ["fr", "en"]) for (const largeur of [390, 1440]) await verifier(nav, lg, largeur);
  } finally { await nav.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });

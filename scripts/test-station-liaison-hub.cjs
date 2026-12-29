// SPDX-License-Identifier: AGPL-3.0-or-later
// Vrais branchements de la page, sans serveur ni navigateur.
"use strict";
const path = require("node:path"), fs = require("node:fs"), vm = require("node:vm"), assert = require("node:assert/strict");
const dir = process.argv[2] || path.join(__dirname, "../c_port/station-reseau/vigie");
const src = fs.readFileSync(path.join(dir, "reglages-appairage.js"), "utf8");

function page(host, linked, agree, flow = null) {
  const events = {}, messages = [], sent = [], dialogs = [];
  const input = { value: host, addEventListener() {} };
  const button = {
    addEventListener(k, fn) { if (k === "click") events[this.act] = fn; },
    closest() { return main; }
  };
  const main = {
    querySelector: k => k.includes("ap:host") ? input : null,
    querySelectorAll(k) {
      const m = /^\[data-ra="([^"]+)"\]$/.exec(k);
      return m && ["relier", "refaire"].includes(m[1]) ? [{ ...button, act: m[1] }] : [];
    }
  };
  const link = linked ? { url: "https://example.invalid:8443", pipeline: "A" } : null;
  const d = { page: { set: { pipelines: [{ id: "A", hub_link: link }] },
    rg: { pairing: { flow, hubs: link ? [link] : [] } } }, status: { logged_in: true, pipelines: [] } };
  const record = (p, body) => { sent.push([p, JSON.parse(JSON.stringify(body))]); return new Promise(() => {}); };
  const o = { langue: () => "fr", muet: () => false, rendre() {}, api: (p, opts) => record(p, opts.corps) };
  const ctx = {
    location: { hash: "" }, document: { hidden: false, addEventListener() {} },
    window: { addEventListener() {}, confirm(t) { dialogs.push(t); return agree; } },
    VR: { brouillon: {}, recepteurs: s => s.pipelines, brancherChamps() {}, val: (k, def) => k === "ap:host" ? host : def,
      annoncer: (_, msg) => messages.push(msg), ecrire: (_, lg, p, body) => record(p, body) },
    Vigie: { page: def => def.brancher(main, d, o) },
    clearTimeout() {}, setTimeout() {}
  };
  vm.runInNewContext(src, ctx);
  return { sent, messages, dialogs, click: k => events[k]() };
}

for (const [adresse, destination] of [
  ["example.invalid", "example.invalid:8443"], ["127.0.0.1:8888", "127.0.0.1:8888"],
  [" https://example.invalid:443/ ", "example.invalid:443"]
]) {
  for (const [linked, agree] of [[false, false], [true, false], [true, true]]) {
    const p = page(adresse, linked, agree);
    p.click("relier");
    assert.equal(p.dialogs.length, linked ? 1 : 0);
    if (linked) assert.ok(p.dialogs[0].includes(destination));
    assert.deepEqual(p.sent, linked && !agree ? [] : [["/api/pairing/start", {
      url: "https://" + destination, pipeline: "A", pipelines: ["A"], replace: linked
    }]]);
    if (p.sent.length) {
      p.click("relier");
      assert.equal(p.sent.length, 1, "un seul envoi au double clic");
    }
  }
}
for (const adresse of ["", "http://example.invalid", "https://nom@example.invalid", "example.invalid:0", "example.invalid:65536", "example.invalid/x"]) {
  const p = page(adresse, false, false);
  p.click("relier");
  assert.match(p.messages.join(" "), /adresse du hub/i);
  assert.deepEqual(p.sent, []);
}
const direct = page("", true, false);
direct.click("refaire");
assert.ok(direct.dialogs[0].includes("example.invalid:8443"));
assert.deepEqual(direct.sent, [], "même le bouton Refaire exige l’accord");
console.log("Adresse unique, premier envoi, double clic et remplacement confirmé OK");

// Le rendu et les actions emploient les composants de la vraie page.
const test = require("node:test");
const commun = fs.readFileSync(path.join(dir, "reglages-commun.js"), "utf8");
const ancien = "https://hub.example";
const liaison = (id, url = ancien) => ({ pipeline: id, url });
function vue({ ids = ["A"], refus = [], flow = null, lg = "fr", accord = false, retrait = {}, restees } = {}) {
  const d = {
    page: {
      set: { pipelines: ids.map(id => ({ id, hub_link: liaison(id) })) },
      rg: { pairing: { flow, hubs: ids.map(id => liaison(id)) } }
    },
    status: { logged_in: true, pipelines: ids.map(id => ({ id })),
      hubs: ids.map(id => ({ ...liaison(id), state: refus.includes(id) ? "refused" : "ok" })) }
  };
  if (restees) d.page.rg.pairing.withdrawals = restees;
  let def;
  const envois = [], dialogues = [], actions = {}, lectures = [], minuteries = new Map();
  let prochaine = 0, relectures = 0;
  let statut = d.status;
  const ctx = vm.createContext({
    location: { hash: "" }, document: { hidden: false, addEventListener() {}, querySelector: () => null },
    window: { addEventListener() {}, confirm(t) { dialogues.push(t); return accord; } },
    VigieVue: { sansRecepteur: () => '<div data-sans-recepteur></div>' },
    Vigie: { esc: x => String(x).replaceAll("&", "&amp;").replaceAll("<", "&lt;"), Muet: class {}, page: p => { def = p; } },
    clearTimeout(k) { minuteries.delete(k); },
    setTimeout(fn, ms) { minuteries.set(++prochaine, { fn, ms }); return prochaine; }
  });
  vm.runInContext(commun, ctx);
  vm.runInContext(src, ctx);
  const o = { langue: () => lg, muet: () => false, rendre() {}, rafraichir() { relectures++; },
    api: async (route, options) => {
      if (!options) {
        lectures.push(route);
        return route === "/api/status" ? statut : d.page.rg;
      }
      envois.push([route, JSON.parse(JSON.stringify(options.corps))]);
      return route.endsWith("/cancel") ? retrait : {};
    } };
  const html = () => def.contenu(lg, d, o);
  const rendu = html();
  const champ = { value: (rendu.match(/<input[^>]*\bvalue="([^"]*)"/) || [])[1], addEventListener() {} };
  const main = {
    querySelector: k => k.includes("ap:host") ? champ : null,
    querySelectorAll(k) {
      const m = /^\[data-ra="([^"]+)"\]$/.exec(k);
      if (k === '[data-form="liaison"] [role="switch"]') return [{
        getAttribute() { return "false"; }, setAttribute() {},
        addEventListener(evt, fn) { if (evt === "click") actions.option = fn; }
      }];
      return m && ["refaire", "relancer", "annuler", "confiance"].includes(m[1]) && rendu.includes(k.slice(1, -1)) ?
        [{ addEventListener(evt, fn) { if (evt === "click") actions[m[1]] = fn; } }] : [];
    }
  };
  def.brancher(main, d, o);
  return { html, d, def, champ, envois, dialogues, clic: k => actions[k](), lectures, relectures: () => relectures,
    attente: () => minuteries.size, async suivant(hubs) {
      statut = { ...statut, hubs };
      assert.equal(minuteries.size, 1);
      const [k, t] = [...minuteries][0];
      minuteries.delete(k);
      assert.ok(t.ms >= 3000);
      await t.fn();
    } };

}
function contient(html, texte) { assert.ok(html.includes(texte), "texte attendu « " + texte + " »"); }
test("Accès révoqué sur une seule des deux liaisons, puis rétabli", () => {
  const p = vue({ ids: ["A", "B"], refus: ["B"] });
  const html = p.html();
  contient(html, "Accès refusé par le hub");
  contient(html, "Relier de nouveau");
  contient(html.split('<div class="g">')[0], "Récepteur 2 · B");
  assert.ok(!html.includes("Reliée.") && !html.includes("2 récepteurs reliés"));
  const lignes = html.match(/<tr><td.*?<\/tr>/g);
  assert.equal(lignes.length, 2);
  contient(lignes[0], "Reliée");
  assert.ok(!lignes[0].includes("Accès refusé"));
  contient(lignes[1], "Accès refusé par le hub");
  contient(lignes[1], "color:var(--errt)");
  assert.ok(!lignes[1].includes("Reliée"));
  p.clic("refaire");
  assert.match(p.dialogues[0], /de B /);
  assert.deepEqual(p.envois, []);
  p.d.status.hubs[1].state = "ok";
  contient(p.html(), "2 récepteurs reliés");
  assert.ok(!p.html().includes("Accès refusé"));
});
test("Refus reçu pendant que la page reste ouverte sur une liaison saine", async () => {
  const p = vue();
  await p.suivant([{ ...liaison("A"), state: "refused" }]);
  assert.deepEqual(p.lectures, ["/api/status"]);
  assert.equal(p.relectures(), 1);
  assert.deepEqual(p.envois, []);
});
test("Surveillance du refus sans soumettre de demande ni écraser un choix", async () => {
  const p = vue({ refus: ["A"] });
  await p.suivant(p.d.status.hubs);
  assert.deepEqual(p.lectures.sort(), ["/api/status", "/api/vigie/reglages"]);
  assert.equal(p.relectures(), 0);
  assert.equal(p.attente(), 1);
  p.clic("option");
  assert.equal(p.attente(), 0);
  assert.deepEqual(p.envois, []);
  const q = vue({ refus: ["A"] });
  await q.suivant([{ ...liaison("A"), state: "ok" }]);
  assert.equal(q.relectures(), 1);
  assert.deepEqual(q.envois, []);
});
test("Refaire conserve le port HTTPS implicite d'une liaison enregistrée", () => {
  const p = vue({ accord: true });
  p.clic("refaire");
  assert.deepEqual(p.envois, [["/api/pairing/start", {
    url: ancien + ":443", pipeline: "A", pipelines: ["A"], replace: true
  }]]);
});
const auto = { state: "refused", automatic: true, url: ancien, pipelines: ["A"], decision: { reason: "refus du banc" } };
test("Accès révoqué puis refus, avertissement avant l’abandon et reprise manuelle", async () => {
  const refus = ["A"];
  const p = vue({ refus, flow: auto });
  contient(p.html(), "Accès refusé par le hub");
  contient(p.html(), "refus du banc");
  contient(p.html(), "Relier de nouveau");
  contient(p.html(), "reprise automatique");
  p.clic("annuler");
  assert.match(p.dialogues[0], /reprise automatique/);
  assert.deepEqual(p.envois, []);
  const q = vue({ refus, flow: auto, accord: true, lg: "en" });
  contient(q.html(), "Access denied by the hub");
  contient(q.html(), "Link again");
  q.clic("annuler");
  assert.match(q.dialogues[0], /automatic retries/);
  assert.deepEqual(q.envois, [["/api/pairing/cancel", {}]]);
  const r = vue({ refus, flow: auto, accord: true });
  r.clic("relancer");
  await new Promise(resolve => setImmediate(resolve));
  assert.deepEqual(r.envois, [["/api/pairing/cancel", {}], ["/api/pairing/start", {
    url: ancien + ":443", pipeline: "A", pipelines: ["A"], replace: true
  }]]);
});
test("Attente et erreur localisées sans traduire le motif de l'administrateur", () => {
  for (const [state, message_code, mots] of [
    ["waiting", "receiver_absent", /receiver.*disconnected/i],
    ["waiting", "clock", /clock/i],
    ["waiting", "unreachable", /unreachable.*HTTPS port for Stations/i],
    ["waiting", "serial_wait", /serial number/i],
    ["waiting", "interrupted", /interrupted/i],
    ["error", "confirmation_failed", /rejected the confirmation.*administrator/i],
    ["error", "settings_conflict", /settings changed.*approval/i],
    ["waiting", "settings_changed", /resuming the request/i],
    ["error", "key_invalid", /key.*(missing|read|invalid)/i],
    ["error", "unknown", /check.*link/i]
  ]) {
    const p = vue({ lg: "en", flow: { ...auto, state, message_code, message: "Message français", decision: null } });
    assert.ok(!p.html().includes("Message français"), message_code);
    assert.ok(mots.test(p.html()), message_code);
  }
  const p = vue({ flow: { ...auto, state: "waiting", message_code: "receiver_absent" } });
  contient(p.html(), "Récepteur débranché, la demande reprendra à son retour.");
  const port = vue({ flow: { ...auto, state: "waiting", message_code: "unreachable" } });
  contient(port.html(), "Hub injoignable");
  contient(port.html(), "le port HTTPS des Stations");
  const q = vue({ lg: "en", flow: auto });
  contient(q.html(), "refus du banc");
  const erreur = vue({ flow: { state: "error", message_code: "settings_conflict", url: ancien, pipelines: ["A"] } });
  contient(erreur.html(), "Les réglages ont changé après l’accord du hub.");
  const confirmation = vue({ flow: { state: "error", message_code: "confirmation_failed", url: ancien, pipelines: ["A"] } });
  contient(confirmation.html(), "Confirmation refusée par le hub.");
  assert.ok(!confirmation.html().includes("réessayer"));
});
test("Horloge en attente après écriture, confirmation à suivre sans annulation", () => {
  for (const lg of ["fr", "en"]) {
    for (const state of ["confirming", "waiting"]) {
      const flow = { state, saved: true, message_code: "clock", automatic: true, url: ancien, pipelines: ["A"] };
      const p = vue({ flow, lg });
      const statut = p.html().match(/<p role="status"[^>]*>([^<]*)<\/p>/);
      assert.ok(statut);
      assert.match(statut[1], lg === "fr" ? /Liaison enregistrée.*confirmation.*synchronisation/ : /Link saved.*confirmation.*clock/);
      assert.doesNotMatch(p.html(), /data-ra="(?:annuler|relancer|refaire|relier)"|reprise automatique|automatic retries/);
      assert.equal(p.attente(), 1);
      assert.deepEqual(p.envois, []);
    }
  }
});
test("Réglages illisibles, diagnostic distinct du refus d’écriture", () => {
  for (const lg of ["fr", "en"]) {
    const flow = { state: "waiting", message_code: "settings_unreadable", url: ancien, pipelines: ["A"] };
    const p = vue({ flow, lg });
    assert.match(p.html(), lg === "fr" ? /Réglages momentanément illisibles.*réessayer/ : /cannot read its settings.*retry/);
    assert.doesNotMatch(p.html(), /droits d’écriture|write permissions/);
    assert.equal(p.attente(), 1);
    flow.message_code = "storage";
    assert.match(p.html(), lg === "fr" ? /droits d’écriture/ : /write permissions/);
    assert.deepEqual(p.envois, []);
  }
});
test("Récepteur supprimé, abandon seul même si une autre chaîne subsiste", async () => {
  for (const lg of ["fr", "en"]) {
    for (const ids of [[], ["B"]]) {
      const flow = { state: "error", message_code: "receiver_missing", url: ancien, pipelines: ["toit"] };
      const p = vue({ ids, flow, lg });
      assert.match(p.html(), lg === "fr" ? /ne figure plus dans les réglages/ : /no longer in the Station settings/);
      contient(p.html(), "toit");
      contient(p.html(), lg === "fr" ? "Abandonner" : "Give up");
      assert.doesNotMatch(p.html(), /data-sans-recepteur|data-ra="(?:relancer|refaire|relier|confiance)"|data-lien=|ap:host/);
      assert.deepEqual(p.envois, []);
      assert.equal(p.attente(), 0);
      p.clic("annuler");
      await new Promise(resolve => setImmediate(resolve));
      assert.deepEqual(p.envois, [["/api/pairing/cancel", {}]]);
      assert.equal(p.relectures(), 1);
    }
    const p = vue({ ids: [], flow: { ...auto, state: "error", message_code: "receiver_missing" }, lg });
    p.clic("annuler");
    assert.match(p.dialogues[0], lg === "fr" ? /reprise automatique/ : /automatic retries/);
    assert.deepEqual(p.envois, []);
  }
});
test("Abandon, la page dit si la demande reste sur le hub", async () => {
  for (const lg of ["fr", "en"]) {
    for (const [message_code, mots] of [
      ["cancelled", null],
      ["not_withdrawn", lg === "fr" ? /pas confirmé son retrait.*réessaiera.*sept jours/ : /not confirmed its withdrawal.*will retry.*seven days/],
      ["already_accepted", lg === "fr" ? /déjà acceptée.*administrateur/ : /already accepted.*administrator/]
    ]) {
      for (const ids of [["A"], []]) {
        const flow = { state: "error", message_code: ids.length ? "bad_reply" : "receiver_missing", url: ancien, pipelines: ["A"] };
        const p = vue({ ids, lg, flow, retrait: { state: "cancelled", message: "Message français", message_code } });
        p.clic("annuler");
        await new Promise(resolve => setImmediate(resolve));
        assert.deepEqual(p.envois, [["/api/pairing/cancel", {}]]);
        p.d.page.rg.pairing.flow = null;
        const zone = p.html().match(/<p role="status" data-retour-reglage[^>]*>([^<]*)<\/p>/);
        assert.ok(zone, "zone de message présente");
        if (mots) assert.match(zone[1], mots);
        else assert.equal(zone[1], "");
        if (lg === "en") assert.ok(!p.html().includes("Message français"));
      }
    }
  }
});
test("Demande abandonnée, rappel gardé jusqu’à la réponse du hub", async () => {
  for (const lg of ["fr", "en"]) {
    for (const [message_code, mots] of [
      ["not_withdrawn", lg === "fr" ? /pas confirmé son retrait/ : /not confirmed its withdrawal/],
      ["already_accepted", lg === "fr" ? /déjà acceptée/ : /already accepted/]
    ]) {
      const flow = { state: "error", message_code: "receiver_missing", url: "https://autre.example", pipelines: ["A"] };
      for (const cas of [{}, { ids: [] }, { flow }]) {
        const p = vue({ ...cas, lg, restees: [{ url: ancien, message_code }] });
        const rappel = p.html().split("data-demande-restee")[1];
        assert.ok(rappel, "rappel présent");
        assert.match(rappel, mots);
        contient(rappel, "hub.example");
        contient(rappel, lg === "fr" ? "Demande abandonnée" : "Dropped request");
      }
    }
  }
  assert.ok(!vue().html().includes("data-demande-restee"));
  // Page ouverte : relue seulement quand la réponse du hub change le rappel.
  const p = vue({ restees: [{ url: ancien, message_code: "not_withdrawn" }] });
  await p.suivant(p.d.status.hubs);
  assert.equal(p.relectures(), 0);
  p.d.page.rg = { pairing: { ...p.d.page.rg.pairing, withdrawals: undefined } };
  await p.suivant(p.d.status.hubs);
  assert.equal(p.relectures(), 1);
  assert.deepEqual(p.envois, []);
});
test("Accord donné avant l’abandon, la page dit que la liaison se termine", async () => {
  for (const lg of ["fr", "en"]) {
    const flow = { state: "pending", message_code: "", url: ancien, pipelines: ["A"] };
    const p = vue({ lg, flow, retrait: { state: "pending", message: "Message français", message_code: "accepted_first" } });
    p.clic("annuler");
    await new Promise(resolve => setImmediate(resolve));
    const zone = p.html().match(/<p role="status" data-retour-reglage[^>]*>([^<]*)<\/p>/);
    assert.match(zone[1], lg === "fr" ? /déjà accepté.*se termine/ : /already accepted.*being completed/);
  }
});
test("Relance, rappel de l’ancienne demande seulement si l’adresse change", async () => {
  for (const [adresse, rappel] of [["hub.example:443", false], ["autre.example", true]]) {
    const flow = { state: "error", message_code: "bad_reply", url: ancien, pipelines: ["A"] };
    const p = vue({ accord: true, flow, retrait: { state: "cancelled", message_code: "not_withdrawn" } });
    p.champ.value = adresse;
    p.clic("relancer");
    await new Promise(resolve => setImmediate(resolve));
    assert.deepEqual(p.envois.map(x => x[0]), ["/api/pairing/cancel", "/api/pairing/start"]);
    assert.equal(/pas confirmé son retrait/.test(p.html()), rappel);
  }
});
test("no_pairing relit une seule fois les liaisons sans relancer la demande", async () => {
  const p = vue();
  let suivis = 0, lectures = 0, reglages = 0;
  p.d.page = await p.def.charger(async chemin => {
    if (chemin === "/api/settings") { reglages++; return p.d.page.set; }
    if (chemin === "/api/status") return p.d.status;
    if (chemin === "/api/vigie/reglages") {
      lectures++;
      return { pairing: { flow: lectures === 1 ? { ...auto, state: "pending" } : null, hubs: [liaison("A")] } };
    }
    assert.equal(chemin, "/api/pairing/poll");
    suivis++;
    throw Object.assign(new Error("aucune demande"), { statut: 404, code: "no_pairing" });
  });
  assert.deepEqual([suivis, lectures, reglages], [1, 2, 2]);
  contient(p.html(), "Reliée.");
  assert.ok(!p.html().includes("Liaison interrompue"));
});

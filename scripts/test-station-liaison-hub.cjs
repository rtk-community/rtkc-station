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

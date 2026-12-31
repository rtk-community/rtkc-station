// SPDX-License-Identifier: AGPL-3.0-or-later
"use strict";
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

const dir = process.argv[2] || path.join(__dirname, "../c_port/station-reseau/vigie");
function lire(nom) {
  return fs.readFileSync(path.join(dir, nom), "utf8");
}

const pages = {};
const contexte = vm.createContext({
  atob, location: { hash: "" }, window: { addEventListener() {} },
  Vigie: { page(p) { pages[p.sous] = p; } }
});
const coquille = lire("coquille.js");
vm.runInContext(coquille.slice(coquille.indexOf("  function esc(s)"), coquille.indexOf("  function remplir(")), contexte);
vm.runInContext("Object.assign(Vigie, { esc, nombre });", contexte);
for (const nom of ["flux-commun.js", "flux.js", "flux-detail.js"]) {
  vm.runInContext(lire(nom), contexte, { filename: nom });
}

const maintenant = Date.now();
const taux = { 1005: [0.01, null], 1006: [0, 0.1], 1019: [1, 0], 1077: [0, 1.25], 1087: [10, 12.34], 1097: [null, null], 1033: [0, 0] };
const types = Object.fromEntries(Object.keys(taux).map(n => [n, { count: 60, last_ms: maintenant }]));
const d = { status: { now_ms: maintenant, pipelines: [
  { id: "A", inputs: [{ state: "receiving", bytes: 42, label: "A" }], outputs: [{ state: "connected", bytes_sent: 42 }], types },
  { id: "B", inputs: [{ state: "receiving", bytes: 42, label: "B" }], outputs: [], types: {} }
] }, page: { hist: { chains: [{ id: "A", t: [maintenant - 10000, maintenant], types: taux }] } } };

function ligne(html, type) {
  const match = html.match(new RegExp('<tr><td(?: class="m")?>' + type + '<.*?</tr>'));
  assert.ok(match, "Ligne RTCM " + type + " absente");
  return match[0];
}

for (const lg of ["fr", "en"]) {
  const fr = lg === "fr";
  const comparaison = pages["flux.html"].contenu(lg, d);
  const detail = pages["flux-detail.html"].contenu(lg, d);
  for (const [page, html] of [["Comparaison", comparaison], ["Détail", detail]]) {
    for (const [type, attendu] of [
      [1005, fr ? "0,01 Hz (≈ 0,6 msg/min)" : "0.01 Hz (≈ 0.6 msg/min)"],
      [1006, fr ? "0,1 Hz (≈ 6 msg/min)" : "0.1 Hz (≈ 6 msg/min)"],
      [1019, fr ? "toutes les 2 s" : "every 2 s"],
      [1033, fr ? "rare" : "rare"],
      [1077, fr ? "1,25 Hz" : "1.25 Hz"],
      [1087, fr ? "12,34 Hz" : "12.34 Hz"],
      [1097, "—"]
    ]) {
      assert.ok(ligne(html, type).includes('>' + attendu + '</td>'), page + " " + lg + " " + type + " doit afficher " + attendu);
    }
  }
  assert.ok(comparaison.includes(fr ? "dernière cadence mesurée par récepteur" : "last measured rate per receiver"));
  assert.ok(detail.includes(fr ? "<th>Dernière cadence</th>" : "<th>Last rate</th>"));
  assert.ok(ligne(comparaison, 1005).includes(fr ? ">non observé</td>" : ">not observed</td>"));
  const absent = { ...d, page: {} };
  assert.ok(pages["flux.html"].contenu(lg, absent).includes(fr ? "Le compteur des messages n'est pas lisible." : "The message counter cannot be read."));
  assert.ok(ligne(pages["flux-detail.html"].contenu(lg, absent), 1005).includes(">—</td>"));
}
console.log("Cadences RTCM, zéros et mesures absentes dans Comparaison et Détail en français et anglais OK");

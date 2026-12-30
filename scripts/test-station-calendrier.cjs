// SPDX-License-Identifier: AGPL-3.0-or-later
// Une journée UTC peut commencer la veille chez la personne qui lit la page.
"use strict";
const path = require("node:path"), fs = require("node:fs"), vm = require("node:vm"), assert = require("node:assert/strict");
const dir = process.argv[2] || path.join(__dirname, "../c_port/station-reseau/vigie");
process.env.TZ = "America/Guadeloupe";
let page;
const contexte = vm.createContext({ atob, location: { hash: "" },
  Vigie: { esc: String, nombre: (x, lg, n) => x.toFixed(n), page: p => { page = p; } } });
vm.runInContext('Date.now = () => Date.parse("2026-01-01T12:00:00Z")', contexte);
for (const fichier of ["flux-commun.js", "flux-dispo.js"]) {
  vm.runInContext(fs.readFileSync(path.join(dir, fichier), "utf8"), contexte, { filename: fichier });
}
const jour = { day: "2026-01-01", availability_pct: 99, down_s: 7199, cuts: 2 };
const d = { status: { pipelines: [{ id: "rx" }] }, page: {
  dispo: { chains: [{ id: "rx", availability_pct: 99, days: [jour] }] },
  coup: { outages: [{ chain: "rx", from_ms: Date.parse("2026-01-01T02:05:00Z"), s: 7199, cause: "reception" }] }
} };
const fr = page.contenu("fr", d);
assert.ok(fr.includes("mesurée depuis le 1 janv."));
assert.ok(fr.includes("<span>1 janv.</span>"));
assert.ok(fr.includes("31 déc. 22:05"));
assert.equal((fr.match(/role="img" aria-label="\d{4}-\d\d-\d\d UTC/g) || []).length, 30);
assert.ok(fr.includes('title="2025-12-31 UTC · aucune mesure ce jour"'));
assert.ok(fr.includes('title="2026-01-01 UTC · 99.00 % · Coupures terminées 2 · 2 h 00"'));
assert.ok(!fr.includes("1 h 60"));
// La coupure en cours est déjà visible dans la liste mais absente du cumul du jour.
jour.cuts = 0;
jour.down_s = 0;
d.page.coup.outages[0].ongoing = true;
const actif = page.contenu("en", d);
assert.ok(actif.includes("Completed outages 0 · 0 s"));
assert.ok(actif.includes("(ongoing)"));
jour.cuts = 100;
jour.down_s = 5050;
const borne = page.contenu("fr", d);
assert.ok(borne.includes("<details><summary"));
assert.ok(borne.includes("<li>2026-01-01 UTC · 99.00 % · Coupures terminées ≥ 100 · 1 h 24</li>"));
delete jour.down_s;
delete jour.cuts;
const en = page.contenu("en", d);
assert.ok(en.includes("measured since 1 Jan"));
assert.ok(en.includes("31 Dec 22:05"));
assert.ok(en.includes('title="2026-01-01 UTC · 99.00 %"'));
console.log("Calendrier UTC et heures locales des coupures en français et anglais OK");

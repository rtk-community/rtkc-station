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
assert.equal((fr.match(/role="img" aria-label="\d{1,2} [^ "]+ · /g) || []).length, 30);
assert.ok(fr.includes('title="31 déc. · aucune mesure ce jour"'));
assert.ok(fr.includes('title="1 janv. · 99.00 % · 2 coupures terminées, 2 h 00 sans diffusion"'));
assert.ok(fr.includes("<p>Jours UTC.</p>"));
assert.ok(!fr.includes("1 h 60"));
// La coupure en cours est déjà visible dans la liste mais absente du cumul du jour.
jour.cuts = 0;
jour.down_s = 0;
d.page.coup.outages[0].ongoing = true;
const actif = page.contenu("en", d);
assert.ok(actif.includes("1 Jan · 99.00 % · no completed outage, one outage ongoing"));
assert.ok(actif.includes("(ongoing)"));
jour.cuts = 100;
jour.down_s = 5050;
const borne = page.contenu("fr", d);
assert.ok(borne.includes("<details><summary"));
assert.ok(borne.includes("<li>1 janv. · 99.00 % · au moins 100 coupures terminées, 1 h 24 sans diffusion, une coupure en cours</li>"));
// La liste détaillée est bornée : la tuile donne alors un minimum, pas un total contraire au calendrier.
assert.ok(borne.includes(">environ 100</div>"));
assert.ok(borne.includes("durée totale au moins 2 h 00"));
assert.ok(borne.includes("parmi les coupures détaillées"));
assert.ok(!fr.includes("au moins") && !fr.includes("environ"));
// Une journée passée dit son compte et son total.
d.page.dispo.chains[0].days = [{ day: "2025-12-31", availability_pct: 95.83, down_s: 3600, cuts: 1 }, { day: "2025-12-30", availability_pct: 100, down_s: 0, cuts: 0 }, jour];
const passe = page.contenu("fr", d);
assert.ok(passe.includes("31 déc. · 95.83 % · 1 coupure, 1 h 00 au total"));
assert.ok(passe.includes("30 déc. · 100.00 % · aucune coupure<"));
d.page.dispo.chains[0].days = [jour];
delete jour.down_s;
delete jour.cuts;
const en = page.contenu("en", d);
assert.ok(en.includes("measured since 1 Jan"));
assert.ok(en.includes("31 Dec 22:05"));
assert.ok(en.includes('title="1 Jan · 99.00 %"'));
console.log("Calendrier UTC et heures locales des coupures en français et anglais OK");

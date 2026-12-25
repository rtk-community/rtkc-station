// SPDX-License-Identifier: AGPL-3.0-or-later
"use strict";
const fs = require("node:fs"), vm = require("node:vm"), path = require("node:path"), assert = require("node:assert/strict");
const dir = process.argv[2] || path.join(__dirname, "../c_port/station-reseau/vigie");
const src = f => fs.readFileSync(path.join(dir, f), "utf8");
const ctx = {Vigie:{esc:String,page(){}},window:{addEventListener(){}},location:{pathname:"reglages.html",hash:""}};
vm.runInNewContext(src("reglages-commun.js"),ctx);
vm.runInNewContext(fs.readFileSync(path.join(process.argv[3]||dir,"reglages.js"),"utf8").replace("Vigie.page({",
  "Object.assign(Vigie,{verifier,champsConnexion,champsEnreg,T}); Vigie.page({"),ctx);
const {VR,Vigie:V} = ctx;
const q = {id:"r1",station:{antenna:"A",pco_l1_neu_mm:[0,1.5,2]},inputs:[{kind:"serial",device:"USB 1",baud:4800}]};
const set = {ports:[{path:"USB 1"},{path:"USB 2"}],pipelines:[q,{id:"r2",inputs:[{kind:"serial",device:"USB 2"}]}]};
for (const lg of ["fr","en"]) {
  const html=V.champsConnexion(V.T[lg],{page:{set}},q,"r1:");
  assert.ok(html.includes(lg==="fr"?"USB 2 · utilisé par r2":"USB 2 · used by r2"));
  assert.ok(!html.includes("USB 1 ·"));
}
console.log("Port occupé indiqué dans les deux langues");

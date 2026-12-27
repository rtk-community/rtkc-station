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
// Même limite que la Station : chaque récepteur branché compte, y compris un secours dans la même chaîne.
vm.runInNewContext(src("reglages-station.js").replace("Vigie.page({","Vigie.ajoutsStation=ajouts;Vigie.T2=T;Vigie.page({"),
  Object.assign(ctx,{URLSearchParams,location:{pathname:"reglages-station.html",search:"",hash:""},VR,VigieVue:{detection:()=>""}}));
const serie=n=>({kind:"serial",device:"USB "+n,label:"USB "+n});
const chaines=[{id:"a",inputs:[serie(1),serie(2),{kind:"ntrip",label:"Secours"},{kind:"chain",label:"b"}]},{id:"b",inputs:[serie(3),{...serie(9),role:"ephemeris"}]},
  {id:"v",inputs:[{kind:"ntrip",label:"Voisine"}]}];
const page=(lg,pipelines)=>V.ajoutsStation(V.T2[lg],lg,{vigie:{max_receivers:4},page:{set:{ports:[],pipelines,station:{},copies:[]},rg:{},vg:{}}});
for (const [lg,trois,quatre,limite] of [["fr","3 sur 4","4 sur 4","La limite de 4"],["en","3 of 4","4 of 4","The limit of 4"]]) {
  let h=page(lg,chaines);
  assert.ok(h.includes(trois) && !h.includes(limite));
  h=page(lg,chaines.concat({id:"c",inputs:[serie(4)]}));
  assert.ok(h.includes(quatre) && h.includes(limite));
}
console.log("Port occupé indiqué dans les deux langues");

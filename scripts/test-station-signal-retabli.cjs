// SPDX-License-Identifier: AGPL-3.0-or-later
"use strict";
const fs = require("node:fs"), vm = require("node:vm"), path = require("node:path"), assert = require("node:assert/strict");
const dir = process.argv[2] || path.join(__dirname, "../c_port/station-reseau/vigie");
const src=fs.readFileSync(path.join(dir,"accueil.js"),"utf8");
const ctx={T:{fr:{bandeOk:"ok",bandeFaible:x=>"bas "+x,hier:String}}, BAISSE_CN0:4,MONO:"",esc:String,nb:x=>x,
  heureMinute:d=>String(d.getTime()/900000)};
vm.runInNewContext("Date.now=()=>96*900000;"+src.slice(src.indexOf("  function medianes("),src.indexOf("  function recepteurs(")),ctx);
function check(ids,last,want) {
  const pts=Array.from({length:last+1},(_,i)=>({chain:"r1",cn0:ids.includes(i)?29:43,t:(i+1)*900000,up_pct:100}));
  const html=ctx.bande("fr",pts);
  assert.equal((html.match(/bas [0-9]+/)||[])[0],want);
}
check([15],95,undefined);
check([15,94,95],95,"bas 94");
check([15,94],94,undefined);
check([95],95,"bas 95");
vm.runInNewContext("Date.now=()=>96*900000-1000;",ctx);
check([94],94,"bas 94");
check([93],93,undefined);
console.log("6 épisodes de signal faible OK");

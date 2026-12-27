// SPDX-License-Identifier: AGPL-3.0-or-later
"use strict";
const path = require("node:path"), fs = require("node:fs"), vm = require("node:vm"), assert = require("node:assert/strict");
const dir = process.argv[2] || path.join(__dirname, "../c_port/station-reseau/vigie");
const src = fs.readFileSync(path.join(dir, "systeme-entretien.js"), "utf8");
const poll = src.slice(src.indexOf("  function sonderMesure()"),src.indexOf("  function ouvrir()"));
const save = src.slice(src.indexOf('    lie("ssavebtn"'),src.indexOf("  function charger(api)")).replace(/  \}\s*$/,"");
async function run(){
  let stop=0, click, posted, fail=0;
  const M={open:{pipeline:"r1"},antenne:"",sondeur:42,token:"demo"};
  const result={running:false, mean:{lat:45,lon:1,h:4}};
  const ctx={ M, clearInterval:id=>{assert.equal(id,42);stop++;},rendre(){},
    sansTable:()=>false,
    SM:{brut:async()=>{if(!fail++)throw new Error("indisponible");return result;}},
    appel:(p,v)=>{posted=v;return {then(){}};},lie:(k,e,f)=>{click=f;} };
  vm.runInNewContext(poll+save,ctx);
  ctx.sonderMesure();
  await new Promise(resolve=>setImmediate(resolve));
  const kept=stop===0;
  ctx.sonderMesure();
  await new Promise(resolve=>setImmediate(resolve));
  assert.equal(M.survey,result);
  click();
  console.log("Reprise, repère, origine",kept,posted.change.frame==="",posted.change.origin==="");
  assert.equal(stop,1);
  assert.equal(posted.change.pipeline,"r1");
  assert.equal(posted.change.frame,"");
  assert.equal(posted.change.origin,"");
  assert.equal(posted.change.h,4);
}
run().catch(e=>{console.error(e);process.exitCode=1;});

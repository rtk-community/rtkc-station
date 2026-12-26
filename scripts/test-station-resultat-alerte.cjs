// SPDX-License-Identifier: AGPL-3.0-or-later
"use strict";
const path = require("node:path"), fs = require("node:fs"), vm = require("node:vm"), assert = require("node:assert/strict");
const dir = process.argv[2] || path.join(__dirname, "../c_port/station-reseau/vigie");
const src = fs.readFileSync(path.join(dir, "reglages-station.js"), "utf8");
async function run(lg, ok) {
  const values = [], calls = [], last = (at, result, event="test") => ({notify:{last_sent:{event,at_utc:at,ok:result}}});
  const replies = [last("a",true), {queued:true}, last("a",true),last("b",true,"raised"),last("c",ok)];
  const o = {api: async route => {calls.push(route);return replies.shift();}};
  const ctx = {Vigie:{page(){}},VR:{annoncer:(_,msg,level)=>values.push([msg,level]),erreurTexte:String},
    location:{hash:""}, window:{addEventListener(){}},setTimeout:f=>Promise.resolve().then(f)};
  vm.runInNewContext(src.replace("Vigie.page({", "Vigie.essai=essaiAlerte; Vigie.t=T; Vigie.page({"),ctx);
  const b={disabled:false,isConnected:true};
  const first=ctx.Vigie.essai(o,{},ctx.Vigie.t[lg],lg,b);
  b.isConnected=false;
  await ctx.Vigie.essai(o,{},ctx.Vigie.t[lg],lg,{disabled:false,isConnected:true});
  await first;
  assert.equal(calls.filter(s=>s==="/api/notify/test").length,1);
  assert.equal(calls.length,5);
  assert.equal(values.at(-1)[1],ok===true?"ok":"err");
  assert.ok(values.slice(0,-1).every(v=>v[1]!=="ok"));
  assert.equal(b.disabled,false);
}
(async()=>{
  for (const lg of ["fr","en"])for(const ok of [true,false,undefined])await run(lg,ok);
  console.log("6 essais de notification OK");
})().catch(err=>{console.error(err);process.exitCode=1;});

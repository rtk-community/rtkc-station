// SPDX-License-Identifier: AGPL-3.0-or-later
"use strict";
const path = require("node:path"), fs = require("node:fs"), vm = require("node:vm"), assert = require("node:assert/strict");
const dir = process.argv[2] || path.join(__dirname, "../c_port/station-reseau/vigie");
const src=fs.readFileSync(path.join(dir,"reglages-appairage.js"),"utf8");
const fn=src.slice(src.indexOf("    var remplacement ="),src.indexOf('    on("annuler"'));
const li=src.slice(src.indexOf("  function liaison("),src.indexOf("  function depuis("));
function check(linked,agree,empty=false){
  let error="";
  let sent,dialog=0;
  const ctx={main:{querySelectorAll:()=>[]}, on:(k,f)=>f({closest:()=>({querySelector:()=>null})}),
    VR:{annoncer:(_,msg)=>{error=msg;},val:(k,def)=>k==="ap:host"?(empty?"":"example.invalid"):def, ecrire:(o,lg,path,body)=>{sent=body;return {then(){}};}},
    t:{remplacer:(ids,url)=>ids+" "+url},s:{rx:[{id:"A",hub_link:linked}],cible:{id:"A"},hubs:linked?[{pipeline:"A"}]:[]},
    window:{confirm:text=>{assert.match(text,/example\.invalid/);dialog++;return agree;}},lg:"fr",o:{},envoi:false};
  vm.runInNewContext(li+fn,ctx);
  if(empty){assert.match(error,/adresse du hub/);assert.equal(sent,undefined);return;}
  assert.equal(dialog,linked?1:0);
  if(linked&&!agree)assert.equal(sent,undefined);
  else {assert.equal(sent.replace,linked);assert.equal(sent.pipeline,"A");}
}
check(false,false,true);
check(false,false);
check(true,false);
check(true,true);
console.log("Première demande, annulation et remplacement confirmé OK");

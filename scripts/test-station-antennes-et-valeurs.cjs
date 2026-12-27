// SPDX-License-Identifier: AGPL-3.0-or-later
"use strict";
const fs = require("node:fs"), vm = require("node:vm"), path = require("node:path"), assert = require("node:assert/strict");
const dir = process.argv[2] || path.join(__dirname, "../c_port/station-reseau/vigie");
const src = f => fs.readFileSync(path.join(dir, f), "utf8");
const ctx = {Vigie:{esc:String,page(){}},window:{addEventListener(){}},location:{pathname:"reglages.html",hash:""}};
vm.runInNewContext(src("reglages-commun.js"),ctx);
vm.runInNewContext(src("reglages.js").replace("Vigie.page({",
  "Object.assign(Vigie,{verifier,champsConnexion,champsEnreg,T}); Vigie.page({"),ctx);
const {VR,Vigie:V} = ctx;
const q = {id:"r1",station:{antenna:"A",pco_l1_neu_mm:[0,1.5,2]},inputs:[{kind:"serial",device:"USB 1",baud:4800}]};
const count = ()=>Object.keys(V.verifier(V.T.fr, "fr", q).err).length;
const b=VR.brouillon;
const cases={
  pco(){
    assert.equal(count(),0);
    b["r1:pco_n"]="";
    assert.equal(count(),1);
    b["r1:pco_e"]=""; b["r1:pco_u"]="";
    assert.equal(count(),0);
  },
  antenne(){
    const inputs=["antenna","pco_n","pco_e","pco_u"].map((key,j)=>{
      const listeners={};
      const value=["A","0","1,5","2"][j];
      VR.modifie("r1:"+key,value);
      return {tagName:"INPUT",getAttribute:()=>"r1:"+key,hasAttribute:()=>false,value,
        addEventListener:(type,fn)=>(listeners[type]??=[]).push(fn),
        set(x){this.value=x; for(const fn of listeners.change)fn();}};
    });
    ctx.main={querySelector:()=>inputs[0],querySelectorAll:()=>inputs};
    ctx.d={page:{}};ctx.k="r1:";ctx.lg="fr";
    vm.runInNewContext(src("reglages.js").split("    // Antenne connue")[1].split("    // Marquer")[0].split("    var liste =").map((x,i)=>i?"var liste ="+x:"").join(""),ctx);
    VR.brancherChamps(ctx.main,{rendre(){}});
    inputs[0].set("B");
    assert.equal(b["r1:pco_n"],"");
    assert.equal(count(),0);
    inputs[1].set("0");
    assert.ok(count()>0);
    inputs[2].set("2");inputs[3].set("1");
    assert.equal(count(),0);
  },
  vitesse(){assert.match(V.champsConnexion(V.T.fr,{page:{set:{}}},q,"r1:"), /value="4800" selected/);},
  intervalle(){
    const html = V.champsEnreg(V.T.en,"en",q,"r1:",{kind:"rinex",interval_s:300},{});
    assert.match(html,/value="300" selected>300 s/);
  }
};
for (const [k,fn] of Object.entries(cases)) {
  for (const key of Object.keys(b)) delete b[key];
  try {fn(); console.log(k+" OK");} catch(e){console.error(k+" ECHEC "+e.message.substring(0,95));process.exitCode=1;}
}

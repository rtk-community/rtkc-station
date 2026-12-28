// SPDX-License-Identifier: AGPL-3.0-or-later
// Correction proposée par le hub : si un repère n'est pas indiqué, la page le dit et attend une vérification.
// Écart mesuré entre stations voisines (cas « voisines ») : la question ne vient que pour un grand écart.
"use strict";
const assert=require("node:assert/strict");
const {run}=require("./test-station-vigie-avertissements.cjs");
const correction={kind:"corrected",level:"warning",enu:[.032,0,.011],declared:true,outputs:1,align:true,ref_frame:"",frame_check:true};
const cas=[["a-verifier",[correction]],["repere-du-hub",[{...correction,ref_frame:"ITRF2020"}]],
 ["connu",[{...correction,ref_frame:"RGF93",frame_check:false}]],
 ["voisines-grand",[],"etat-position"],["voisines-petit",[],"etat-position"]];
run(cas,(api,nom,lg)=>{const voisines=nom.startsWith("voisines"),grand=nom==="voisines-grand",delta=grand?[.55,.5,.27]:[.032,0,.011];
 if(voisines){const h=api["/api/status"].hubs[0];Object.assign(h.resources.position_check.body,{suggested_delta_basis:"network",suggested_delta_enu_m:delta});
  if(grand)Object.assign(h,{alignment_large:true,alignment_frame_check:{hub:""}});}
 return async(p,scope,posts)=>{
 const main=scope.locator("main"),fen=scope.locator(".voile");
 if(voisines)await main.locator("details.pli",{has:p.locator("[data-corriger=toit]")}).locator("> summary").click();
 await main.locator(voisines?"[data-corriger=toit]":"> .avis [href*=\"correction-\"]").click();await fen.waitFor();
 assert.equal(/30\scm/.test(await fen.innerText()),grand);
 const oui=fen.locator("[data-corr-oui]"),cases=fen.locator("[data-corr-repere]");
 assert(await fen.evaluate(e=>e.firstElementChild.getBoundingClientRect().right<=innerWidth),"fenêtre dans l'écran");
 const attendu={pipeline:"toit",delta_enu_m:delta};
 if(nom==="connu"||nom==="voisines-petit"){assert.equal(await cases.count(),0);}
 else{
  const texte=await fen.innerText(),hub=nom==="repere-du-hub"?"ITRF2020":lg==="fr"?"non indiqué":"not given";
  assert(texte.includes((lg==="fr"?"Repère du hub : ":"Hub reference frame: ").replace(" :","\u00a0:")+hub)||texte.includes((lg==="fr"?"Repère du hub : ":"Hub reference frame: ")+hub),texte);
  assert(await oui.isDisabled());assert.equal(posts.length,0);
  await cases.check();assert(await oui.isEnabled());
  await cases.uncheck();assert(await oui.isDisabled());await cases.check();
  attendu.frame_checked=true;
 }
 await oui.click();await scope.locator(".voile .res").waitFor();
 assert.deepEqual(posts,[["/api/correction/apply",attendu]]);
};}).catch(e=>{console.error(e);process.exitCode=1;});

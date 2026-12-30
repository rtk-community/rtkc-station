// SPDX-License-Identifier: AGPL-3.0-or-later
// Correction proposée par le hub : si un repère n'est pas indiqué, la page le dit et attend une vérification.
// Écart mesuré entre stations voisines (cas « voisines ») : la question ne vient que pour un grand écart.
"use strict";
const assert=require("node:assert/strict");
const {run}=require("./test-station-vigie-avertissements.cjs");
const correction={kind:"corrected",level:"warning",enu:[.032,0,.011],declared:true,outputs:1,align:true,ref_frame:"",frame_check:true};
const cas=[["a-verifier",[correction]],["repere-du-hub",[{...correction,ref_frame:"ITRF2020"}]],
 ["connu",[{...correction,ref_frame:"RGF93",frame_check:false}]],
 ["refus-question",[{...correction,ref_frame:"RGF93",frame_check:false}]],["refus-different",[{...correction,ref_frame:"RGF93",frame_check:false}]],
 ["refus-trop-loin",[{...correction,enu:[3,4.5,0],ref_frame:"RGF93",frame_check:false}]],
 ["refus-perime",[{...correction,ref_frame:"RGF93",frame_check:false}]],
 ["voisines-autre-repere",[],"etat-position"],["voisines-attente",[],"etat-position"],
 ["voisines-grand",[],"etat-position"],["voisines-petit",[],"etat-position"]];
run(cas,(api,nom,lg)=>{const voisines=nom.startsWith("voisines"),grand=nom==="voisines-grand",delta=grand?[.55,.5,.27]:nom==="refus-trop-loin"?[3,4.5,0]:[.032,0,.011];
 if(nom==="refus-trop-loin")api["/api/status"].hubs[0].resources.position_check.body.suggested_delta_enu_m=delta;
 if(voisines){const h=api["/api/status"].hubs[0];Object.assign(h.resources.position_check.body,{suggested_delta_basis:"network",suggested_delta_enu_m:delta});
  if(nom==="voisines-autre-repere")Object.assign(h,{alignment_blocked:true,alignment_frame_differs:true});
  if(nom==="voisines-attente")h.alignment_blocked=true;
  if(h.alignment_blocked)api["/api/position"].pipelines.find(x=>x.id==="toit").hub=
   {verdict:"ok",methods:[{method:"rtk",label:"RTK",status:"ok",offset_enu_mm:[32,0,11],sigma_u_mm:4}],suggested_delta_enu_mm:[32,0,11]};
  if(grand)Object.assign(h,{alignment_large:true,alignment_frame_check:{hub:""}});}
 return async(p,scope,posts)=>{
 const main=scope.locator("main"),fen=scope.locator(".voile");
 if(nom==="voisines-autre-repere"||nom==="voisines-attente"){
  const dit=nom==="voisines-attente"?(lg==="fr"?"Attendez un nouveau contrôle du hub.":"Wait for a new hub check."):
   (lg==="fr"?"Les repères sont différents. Vérifiez ceux de la Station et du hub.":"The reference frames differ. Check the Station and hub settings.");
  await main.getByText(dit).first().waitFor({state:"attached"});assert.equal(await main.locator("[data-corriger]").count(),0);return;
 }
 if(voisines)await main.locator("details.pli",{has:p.locator("[data-corriger=toit]")}).locator("> summary").click();
 await main.locator(voisines?"[data-corriger=toit]":"> .avis [href*=\"correction-\"]").click();await fen.waitFor();
 assert.equal(/30\scm/.test(await fen.innerText()),grand);
 const oui=fen.locator("[data-corr-oui]"),cases=fen.locator("[data-corr-repere]");
 assert(await fen.evaluate(e=>e.firstElementChild.getBoundingClientRect().right<=innerWidth),"fenêtre dans l'écran");
 const attendu={pipeline:"toit",delta_enu_m:delta};
 if(nom==="connu"||nom==="voisines-petit"||nom.startsWith("refus")){assert.equal(await cases.count(),0);}
 else{
  const texte=await fen.innerText(),hub=nom==="repere-du-hub"?"ITRF2020":lg==="fr"?"non indiqué":"not given";
  assert(texte.includes((lg==="fr"?"Repère du hub : ":"Hub reference frame: ").replace(" :","\u00a0:")+hub)||texte.includes((lg==="fr"?"Repère du hub : ":"Hub reference frame: ")+hub),texte);
  assert(await oui.isDisabled());assert.equal(posts.length,0);
  await cases.check();assert(await oui.isEnabled());
  await cases.uncheck();assert(await oui.isDisabled());await cases.check();
  attendu.frame_checked=true;
 }
 if(nom==="refus-trop-loin"||nom==="refus-perime"){
  const loin=nom==="refus-trop-loin",serveur=loin?"écart de 5.41 m : au-delà de 5 m, refaites une mesure plutôt qu'une correction":"observation du hub périmée";
  await p.route("**/api/correction/apply",r=>r.fulfill({status:409,json:{error:serveur,code:loin?"delta_mismatch":"hub_observation_stale"}}));
  await oui.click();await scope.locator(".voile .res").waitFor();const texte=await fen.innerText();
  const dit=lg==="fr"?(loin?"L'écart dépasse 5 m.":"Le contrôle de position du hub est trop ancien"):loin?"The offset is more than 5 m.":"The hub position check is too old";
  assert(texte.includes(dit),texte);assert(!texte.includes(serveur),texte);return;
 }
 if(nom.startsWith("refus")){
  const question=nom==="refus-question";let n=0;
  await p.route("**/api/correction/apply",r=>{posts.push(["/api/correction/apply",r.request().postDataJSON()]);
   if(n++)return r.fulfill({json:{}});
   return r.fulfill({status:409,json:question?{error:"texte du serveur",code:"frame_unconfirmed",hub_frame:"ITRF2020"}:{error:"texte du serveur",code:"frame_mismatch"}});});
  await oui.click();
  if(!question){
   await scope.locator(".voile .res").waitFor();const texte=await fen.innerText();
   assert(texte.includes(lg==="fr"?"Les repères sont différents.":"The reference frames differ."),texte);assert(!texte.includes("texte du serveur"),texte);
   assert.deepEqual(posts,[["/api/correction/apply",attendu]]);return;
  }
  await cases.waitFor();assert((await fen.innerText()).includes("ITRF2020"));assert(await oui.isDisabled());
  await cases.check();await oui.click();await scope.locator(".voile .res").waitFor();
  assert.deepEqual(posts,[["/api/correction/apply",attendu],["/api/correction/apply",{...attendu,frame_checked:true}]]);return;
 }
 await oui.click();await scope.locator(".voile .res").waitFor();
 assert.deepEqual(posts,[["/api/correction/apply",attendu]]);
};}).catch(e=>{console.error(e);process.exitCode=1;});

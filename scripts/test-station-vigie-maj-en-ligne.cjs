// SPDX-License-Identifier: AGPL-3.0-or-later
"use strict";
const {run}=require("./test-station-vigie-avertissements.cjs"),assert=require("node:assert/strict");
const normal={kind:"update",level:"update",version:"1.1.0",severity:"normal",sha256:"a".repeat(64),
 notes:{fr:["Page des réglages plus claire.","Reprise plus rapide après une coupure Internet.","Corrections pour les récepteurs u-blox."],en:["Clearer settings page.","Faster restart after an Internet cut.","Fixes for u-blox receivers."]}};
const red={...normal,version:"1.0.1",level:"critical",severity:"security",notes:{fr:["Un défaut de contrôle d’accès a été corrigé."],en:["An access control issue was fixed."]}};
const cases=[["7-accueil-version-jaune",[normal]],["8-accueil-version-rouge",[red]],
 ...["9-maj-disponible","10-maj-securite","11-maj-avancement","12-maj-controle","13-maj-refusee","17-maj-verification","18-maj-essai","19-maj-redemarrage","20-offre-hub","21-recherche-refusee","22-recherche-reseau","23-conteneur","24-interruption-hub","25-interruption","26-echec-sans-offre"].map(n=>[n,[],"systeme-maj"])];
run(cases,(api,name,lg)=>{
 const n=parseInt(name,10),state=({11:"downloading",12:"confirming",13:"failed",17:"verifying",18:"trying",19:"restarting"})[n]||"available";
 if(n<9)return async(p,scope)=>{await scope.locator(n===7?".avis.nouvelle":".avis.critique").waitFor()};
 api["/api/vigie/maj"].offer=null;
 api["/api/update/online"]={state,daily:true,offer:n===10?red:normal,checked_ms:1796549000000,published_at:"2026-12-05",error:n===13?"signature":null};
 if(n>=23){
   const o=api["/api/update/online"];
   Object.assign(o,{state:"failed",container:n===23,search_failed:n===26,error:n===26?"network":"interrupted",prefer_hub:n<25});
   if(n<25)api["/api/vigie/maj"].offer={version:"1.2.0",notes:"Correctif",update_id:9};
   if(n===26)o.offer=null;
   return async(p,scope)=>{
     const text=await scope.innerText();
     if(n===26){
       assert(text.includes(lg==="fr"?"Recherche impossible":"Could not check"));
       assert(!text.includes(lg==="fr"?"Vous avez la dernière version":"You have the latest version"));
     }else{
       assert(await scope.locator(n===25?"[data-install]":"[data-maj]").count()>0);
       assert(text.includes(n===25?"1.1.0":"1.2.0"));
       assert(text.includes(n===23?(lg==="fr"?"Conteneur":"Container"):(lg==="fr"?"interrompue":"interrupted")));
     }
   };
 }
 if(n>=20){
   const o=api["/api/update/online"];
   Object.assign(o,{state:"failed",search_failed:true,error:n===21?"signature":"network",prefer_hub:n===20});
   if(n===20)api["/api/vigie/maj"].offer={version:"1.2.0",notes:"Correctif",update_id:9};
   return async(p,scope)=>{
     assert.equal(await scope.locator(".pas li").count(),0);
     assert((await scope.innerText()).includes(lg==="fr"?"Recherche impossible":"Could not check"));
     assert(await scope.locator(n===20?"[data-maj]":"[data-install]").count()>0);
     assert((await scope.innerText()).includes(n===20?"1.2.0":"1.1.0"));
   };
 }
 return async(p,scope,posts)=>{
   if(n===9||n===10){
     await scope.locator("[data-install]").click();assert.equal(posts.length,0);
     await Promise.all([p.waitForResponse(r=>r.request().method()==="POST"),scope.locator("[data-ok]").click()]);
     assert.deepEqual(posts,[["/api/update/online/install",{version:(n===10?red:normal).version,sha256:normal.sha256}]]);
   }else{
     assert.equal(await scope.locator(".pas li").count(),5);
     assert.equal((await scope.innerText()).includes(lg==="fr"?"Ne coupez pas":"Do not cut"),n===12||n===19);
   }
 };
}).catch(e=>{console.error(e);process.exitCode=1});

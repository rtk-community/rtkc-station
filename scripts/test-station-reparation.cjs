// SPDX-License-Identifier: AGPL-3.0-or-later
// Réglages refusés : la page dit où est l'erreur, avec quoi la Station tourne, et remet une copie.
"use strict";
const assert=require("node:assert/strict");
const {run}=require("./test-station-vigie-avertissements.cjs");
const copies=[{name:"derniere-bonne",date_utc:"2026-12-05T10:00:00Z",pipelines:2},{name:"station.toml.avant-reglage-x",date_utc:"2026-12-01T10:00:00Z",pipelines:1}];
const config={mode:"derniere_bonne",reason:"reglage",file:"station.toml",line:12,date_utc:"2026-12-05T10:00:00Z",key:"<b>",detail:null,copies};
const etats={
 "normal":null,
 "derniere-bonne":{config},
 "antenne-deplacee":{config:{...config,position_differs:true}},
 "reparation":{config:{...config,mode:"reparation",reason:"syntaxe",date_utc:null,key:null,copies:[]}},
 "page-ailleurs":{page:{asked:"0.0.0.0:8080",open:"0.0.0.0:8081",cause:"port_pris"}}
};
run(Object.keys(etats).map(n=>[n,[]]),(api,nom,lg)=>{
 if(etats[nom])api["/api/status"].rescue=etats[nom];
 return async(p,scope,posts)=>{
  const fr=lg==="fr",bloc=scope.locator("main > [data-secours]");
  if(nom==="normal"){assert.equal(await bloc.count(),0);return;}
  assert(await bloc.evaluate(e=>!e.previousElementSibling));
  const texte=(await bloc.innerText()).replace(/\u00a0/g," ");
  const dit=(f,e)=>assert(texte.includes(fr?f:e),texte);
  if(nom==="page-ailleurs"){dit("ouverte sur 0.0.0.0:8081","open on 0.0.0.0:8081");
   dit("(un autre programme utilise déjà ce port)","(another program already uses this port)");return;}
  if(nom==="reparation"){dit("station.toml, ligne 12 : écriture incorrecte","station.toml, line 12: incorrect syntax");dit("Rien n'est diffusé","Nothing is broadcast");
   dit("Aucune copie utilisable","No usable copy");return;}
  dit("réglage inconnu ou valeur inattendue (<b>)","unknown setting or unexpected value (<b>)");
  dit("La diffusion continue","Broadcasting continues");
  assert.equal(texte.includes(fr?"la position diffusée est celle":"the broadcast position is the one"),nom==="antenne-deplacee");
  assert.equal(await bloc.locator("[data-remettre]").count(),2);
  await bloc.locator("[data-remettre]").nth(1).click();
  await scope.locator("dialog [data-non]").click();assert.deepEqual(posts,[]);
  await bloc.locator("[data-remettre]").nth(1).click();
  await Promise.all([p.waitForResponse(r=>r.url().endsWith("/api/rescue")),scope.locator("dialog [data-oui]").click()]);
  assert.deepEqual(posts,[["/api/rescue",{copy:"station.toml.avant-reglage-x"}]]);
 };
}).catch(e=>{console.error(e);process.exitCode=1;});

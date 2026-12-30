// SPDX-License-Identifier: AGPL-3.0-or-later
// Contrôle de position : la carte principale et la pastille du récepteur sont orange quand la position mesurée s'écarte,
// rouges après un saut, vertes sinon ; la phrase dit l'écart, depuis quand et quoi vérifier.
"use strict";
const assert=require("node:assert/strict");
const {run}=require("./test-station-vigie-avertissements.cjs");
const vu="2026-12-06T08:12:00Z",saut=Date.parse("2026-12-06T09:20:00Z");
const constat=(c,level,title)=>({key:c+"@toit","class":c,family:"pilier",title,cause:"écart mesuré",level,confidence:.9,agents:["position"],chains:["toit"],evidence:[],actions:["Vérifier"],scope:"local",fleet:null,since_utc:vu});
const moved={chain:"toit",hub:"https://hub.example",instance:"test",kind:"moved",level:"warning",enu:[.024,0,.008],neighbours:3,measured_at:Date.parse("2026-12-06T09:25:00Z"),since:Date.parse(vu)};
const cas={
 "vert":{etat:"ok",fond:"ok",puce:["Diffuse","Broadcasting"]},
 "sans-controle":{etat:null,fond:"ok",puce:["Diffuse","Broadcasting"]},
 "orange-ecart":{etat:"drift",fond:"warn",puce:["À surveiller","Watch"],diag:constat("pilier.ecart","warning","La position mesurée s'écarte de la position déclarée"),
  dit:[["écarte de 18 mm à plat et 4 mm en hauteur, depuis 09:12","fixation de l’antenne, puis la position déclarée"],["off by 18 mm horizontally and 4 mm vertically, since 09:12","antenna mount, then the declared position"]]},
 "orange-hub":{etat:"ok",fond:"warn",puce:["À surveiller","Watch"],avis:[moved],dit:[[],[]]},
 "rouge-saut":{etat:"moved",fond:"err",puce:["À vérifier","Check now"],diag:constat("pilier.saut","critical","L'antenne a bougé d'un coup"),
  dit:[["mais une antenne a bougé","d’un coup, de 62 mm à plat et 5 mm en hauteur (10:20)","La diffusion continue"],["but an antenna has moved","suddenly, by 62 mm horizontally and 5 mm vertically (10:20)","Broadcasting continues"]]}
};
run(Object.keys(cas).map(n=>[n,cas[n].avis||[]]),(api,nom,lg)=>{
 const c=cas[nom],i=lg==="fr"?0:1;
 api["/api/pilier"]=c.etat?{chains:[{id:"toit",reference:"voisine",state:c.etat,median_enu_m:c.etat==="ok"?[.007,.008,.002]:[.018,.001,-.004],jump_enu_m:c.etat==="moved"?[.062,0,.005]:null,
  jump_at_ms:c.etat==="moved"?saut:null,fixed_pct:97,last:{sigma_enu_m:[.006,.005,.014]},note:null,window_s:600}]}:{chains:[]};
 if(c.diag)api["/api/agents"].diagnoses=[{...c.diag}];
 return async(p,scope,posts)=>{
  const carte=scope.locator("section.reponse"),texte=(await carte.innerText()).replace(/\u00a0/g," ");
  assert((await carte.getAttribute("class")).includes("reponse-"+c.fond),nom+" : "+await carte.getAttribute("class"));
  const puce=(await scope.locator('[data-rx="0"]').innerText());
  assert(puce.includes(c.puce[i]),nom+" : "+puce);
  for(const s of c.dit?c.dit[i]:[])assert(texte.includes(s),nom+" : "+s+"\n"+texte);
  assert(!/ne diffuse plus|no longer broadcasting/.test(texte),texte);
  if(c.diag){
   const alerte=scope.locator("section.p").filter({hasText:lg==="fr"?"Journal récent":"Recent log"});
   assert(!/Aucune alerte en cours|No active alerts/.test(await alerte.innerText()),nom);
  }
  // La cloche compte l'écart et le saut.
  const cloche=await scope.locator('header .bar > div:last-child > button').nth(1).innerText();
  assert.equal(cloche.trim(),c.diag||c.avis?"1":"",nom+" : cloche « "+cloche+" »");
  assert.deepEqual(posts,[]);
 };
}).catch(e=>{console.error(e);process.exitCode=1;});

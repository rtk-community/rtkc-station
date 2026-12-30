// SPDX-License-Identifier: AGPL-3.0-or-later
// Réglages refusés : la page dit où est l'erreur, avec quoi la Station tourne, et remet une copie.
"use strict";
const assert=require("node:assert/strict");
const {run}=require("./test-station-vigie-avertissements.cjs");
const copies=[{name:"derniere-bonne",date_utc:"2026-12-05T10:00:00Z",pipelines:2},{name:"station.toml.avant-reglage-x",date_utc:"2026-12-01T10:00:00Z",pipelines:1}];
const config={mode:"derniere_bonne",reason:"reglage",file:"station.toml",line:12,date_utc:"2026-12-05T10:00:00Z",key:"<b>",detail:null,copies};
let n=0,m=0;
const etats={
 "normal":null,
 "derniere-bonne":{config},
 "position-illisible":{config:{...config,position_unread:true}},
 "antenne-deplacee":{config:{...config,line:5,key:"port",quarantine:[{pipeline:"toit",distance_m:900,
  old:{ecef:[4201000,168000,4780000],llh:[47.21836412,-.61294785,87.412],antenna:"TRM59800.00 NONE",antenna_height_m:null},
  "new":{ecef:[4201900,168000,4780000],llh:[47.22645123,-.61301422,88.034],antenna:"TRM59800.00 NONE",antenna_height_m:1.5}}]}},
 "tout-en-quarantaine":{config:{...config,line:5,key:"port",quarantine:[]}},
 "tout-sans-connexion":{config:{...config,line:5,key:null,copies:[],quarantine:[]}},
 "reparation":{config:{...config,mode:"reparation",reason:"syntaxe",date_utc:null,key:null,copies:[]}},
 "page-ailleurs":{page:{asked:"0.0.0.0:8080",open:"0.0.0.0:8081",cause:"port_pris"}}
};
run(Object.keys(etats).map(n=>[n,[]]),(api,nom,lg)=>{
 if(etats[nom])api["/api/status"].rescue=etats[nom];
 // Comme la Station (essai mode-secours) : les réglages refusés sont un constat, compté par la cloche.
 const refuses=!!((etats[nom]||{}).config);
 if(refuses)api["/api/agents"].diagnoses=[{key:"config.refusee","class":"config.refusee",family:"config.refusee",title:"Réglages refusés",cause:"station.toml est refusé",level:"critical",confidence:1,agents:["materiel"],chains:[],evidence:[],actions:["Voir l'encadré en haut de la page"],scope:"local",fleet:null,since_utc:"2026-12-06T09:00:00Z"}];
 // Comme la Station : les sorties d'une chaîne en quarantaine sont arrêtées.
 const tues=((etats[nom]||{}).config||{}).quarantine||[];
 const tout=nom.startsWith("tout-"),visiteur=nom==="tout-sans-connexion";
 if(visiteur)api["/api/status"].logged_in=false;
 if(tout)tues.splice(0,9,...api["/api/status"].pipelines.map((x,k)=>visiteur?{pipeline:x.id}:{...etats["antenne-deplacee"].config.quarantine[0],pipeline:x.id,distance_m:900+k}));
 for(const q of tues)for(const o of api["/api/status"].pipelines.find(x=>x.id===q.pipeline).outputs)if(!["file","rinex"].includes(o.kind))Object.assign(o,{state:"disabled",clients:0});
 return async(p,scope,posts)=>{
  const fr=lg==="fr",bloc=scope.locator("main > [data-secours]");
  const cloche=await scope.locator('header .bar > div:last-child > button').nth(1).innerText();
  assert.equal(cloche.trim(),refuses?"1":"",nom+" : cloche « "+cloche+" »");
  if(nom==="normal"){assert.equal(await bloc.count(),0);return;}
  assert(await bloc.evaluate(e=>!e.previousElementSibling));
  const texte=(await bloc.innerText()).replace(/\u00a0/g," ");
  const dit=(f,e)=>assert(texte.includes(fr?f:e),texte);
  if(nom==="page-ailleurs"){dit("ouverte sur 0.0.0.0:8081","open on 0.0.0.0:8081");
   dit("(un autre programme utilise déjà ce port)","(another program already uses this port)");return;}
  if(nom==="reparation"){dit("station.toml, ligne 12 : écriture incorrecte","station.toml, line 12: incorrect syntax");dit("Rien n'est diffusé","Nothing is broadcast");
   dit("Aucune copie utilisable","No usable copy");return;}
  assert.equal(texte.includes(fr?"ne se lit pas dans le fichier":"cannot be read in the refused file"),nom==="position-illisible");
  const q=bloc.locator("[data-quarantaine]"),titre=(await bloc.locator("h2").innerText()).replace(/\u00a0/g," ");
  if(nom==="antenne-deplacee"||tout){
   // La quarantaine en titre, le fichier refusé en cause ; la carte du dessous ne renvoie pas aux sorties.
   assert(titre.endsWith(fr?"en quarantaine : aucune correction ne sort.":"in quarantine: no corrections are sent."),titre);
   dit("Cause : station.toml, ligne 5 : réglage inconnu","Cause: station.toml, line 5: unknown setting");
   const carte=(await scope.locator("section.reponse").innerText()).replace(/\u00a0/g," ");
   assert(carte.includes(fr?"en quarantaine : la position de l’antenne est à confirmer":"in quarantine: the antenna position needs confirming"),carte);
   assert(!/vérifiez ses sorties|check its outputs|Relancer la liaison|Restart the link/.test(carte),carte);
   if(tout){
    assert(carte.includes(fr?"La station ne diffuse plus.":"The station is no longer broadcasting."),carte);
    assert(!/La station diffuse|The station is broadcasting/.test(carte),carte);
    assert(new RegExp((fr?"Débit envoyé":"Data rate sent|Rate sent|Sent rate|Data sent")+"\\s+0([.,]0+)?\\s*kb/s").test(carte),carte);
    dit("Aucun récepteur ne diffuse.","No receiver is broadcasting.");
    assert(!texte.includes(fr?"continuent de diffuser":"keep broadcasting"),texte);
    assert.equal(texte.includes(fr?"Connectez-vous pour voir les positions et confirmer.":"Sign in to see the positions and confirm."),visiteur);
    const n=api["/api/status"].pipelines.length;
    assert.equal(await q.count(),visiteur?0:n);assert.equal(await bloc.locator("[data-garder]").count(),visiteur?0:n);
    assert(await bloc.evaluate(e=>e.scrollWidth<=e.clientWidth));
    if(process.env.CAPTURES)await p.screenshot({path:`${process.env.CAPTURES}/${nom}-${lg}-${p.viewportSize().width}-${m=(m||0)+1}.png`,fullPage:true});
    return;
   }
  }else assert(titre.startsWith("station.toml"),titre);
  assert.equal(await q.count(),nom==="antenne-deplacee"?1:0);
  if(nom==="antenne-deplacee"){
   dit("à 900,00 m de celle qui était diffusée","900.00 m away from the one that was broadcast");
   dit("47,21836412°, -0,61294785°, 87,412 m","47.21836412°, -0.61294785°, 87.412 m");
   dit("47,22645123°","47.22645123°");dit("hauteur d'antenne 1,500 m","antenna height 1.500 m");
   assert(!texte.includes(fr?"La diffusion continue":"Broadcasting continues"));
   assert(await bloc.evaluate(e=>e.scrollWidth<=e.clientWidth));
   if(process.env.CAPTURES)await p.screenshot({path:`${process.env.CAPTURES}/quarantaine-${lg}-${p.viewportSize().width}-${n=(n||0)+1}.png`});
   await q.locator("[data-garder]").click();
   await scope.locator("dialog [data-non]").click();assert.deepEqual(posts,[]);
   await q.locator("[data-garder]").click();
   if(process.env.CAPTURES)await p.screenshot({path:`${process.env.CAPTURES}/confirmer-${lg}-${p.viewportSize().width}-${n}.png`});
   await Promise.all([p.waitForResponse(r=>r.url().endsWith("/api/rescue/position")),scope.locator("dialog [data-oui]").click()]);
   assert.deepEqual(posts,[["/api/rescue/position",{pipeline:"toit"}]]);
   return;
  }
  dit("réglage inconnu ou valeur inattendue (<b>)","unknown setting or unexpected value (<b>)");
  dit("La diffusion continue","Broadcasting continues");
  assert.equal(await bloc.locator("[data-remettre]").count(),2);
  await bloc.locator("[data-remettre]").nth(1).click();
  await scope.locator("dialog [data-non]").click();assert.deepEqual(posts,[]);
  await bloc.locator("[data-remettre]").nth(1).click();
  await Promise.all([p.waitForResponse(r=>r.url().endsWith("/api/rescue")),scope.locator("dialog [data-oui]").click()]);
  assert.deepEqual(posts,[["/api/rescue",{copy:"station.toml.avant-reglage-x"}]]);
 };
}).catch(e=>{console.error(e);process.exitCode=1;});

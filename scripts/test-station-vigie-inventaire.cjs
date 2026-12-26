// SPDX-License-Identifier: AGPL-3.0-or-later
// Contrat des pages existantes. Les textes littéraux, y compris les deux
// langues des confirmations, sont relevés à part des champs et des routes.
"use strict";
const fs = require("node:fs"), path = require("node:path"), assert = require("node:assert/strict");
const dir=path.resolve(__dirname,"../c_port/station-reseau/vigie");
function relever(dir){
  const lire=file=>fs.readFileSync(path.join(dir,file),"utf8");
  const pages={}, fichiers={};
  for(const name of fs.readdirSync(dir).filter(x=>x.endsWith(".html")).sort()){
    const src=[...lire(name).matchAll(/<script[^>]+src="([^"]+\.js)"/g)].map(m=>m[1]).filter(x=>x!=="pages.js");
    pages[name]=src;
    for(const f of src){
      if(fichiers[f]) continue;
      const s=lire(f).replace(/^\s*\/\/[^\n]*/gm,"");
      const tous=(re,i=0)=>[...new Set(Array.from(s.matchAll(re),m=>m[i]))].sort();
      fichiers[f]={
        champs:tous(/\b(?:data-f|data-k|name|for|id)="([a-z0-9_.:-]+)"/gi,1),
        commandes:tous(/\bdata-[\w-]+(?:="[\w:-]+")?/g),
        routes:tous(/\/api\/[\w?/.:-]+/g),
        messages:tous(/\b(?:t|txt|msg|T\[lg\])\.([a-zA-Z]\w*)/g,1),
        textes:tous(/(?:^|[,{]\s*)[\w]+\s*:\s*"((?:[^"\\\n]|\\.){3,})"/gm,1),
        confirmations:tous(/(?:confirm\w*|fenetre\w*|dialog\w*|modal\w*|refus\w*|danger\w*|annul\w*)/gi)
      };
    }
  }
  return {pages,fichiers};
}
module.exports=relever;
if(require.main===module){
  const avant=require("./vigie-inventaire.json"),apres=relever(dir);
  let count=0;
  for(const [name,files] of Object.entries(avant.pages)){
    for(const f of files){assert(apres.pages[name].includes(f),name+" : "+f);count++;}
  }
  for(const [name,groups] of Object.entries(avant.fichiers)){
    for(const [k,values] of Object.entries(groups)){
      const courant=new Set(apres.fichiers[name][k]);
      for(const value of values){assert(courant.has(value),[name,k,value].join(" · "));count++;}
    }
  }
  console.log(Object.keys(avant.pages).length,"pages,",count,"éléments contrôlés");
}

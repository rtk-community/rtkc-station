// SPDX-License-Identifier: AGPL-3.0-or-later
// Une seule page à la fois, fichiers locaux et réponses en mémoire uniquement.
"use strict";
const fs = require("node:fs"), path = require("node:path"), assert = require("node:assert/strict");
const { chromium } = require("playwright-core");
const base = path.resolve(__dirname, "../c_port/station-reseau"), ui = path.join(base, "vigie");
const html = fs.readdirSync(ui).filter(f => f.endsWith(".html"));
function exemple(nom) {
  const fichier = path.join(base, "tests/vigie", nom + ".json");
  return fs.existsSync(fichier) ? JSON.parse(fs.readFileSync(fichier, "utf8")).api : {};
}
function reponses(nom, cas) {
  const api = {...exemple("accueil"), ...exemple("reglages"), ...exemple("systeme-programme"),
    ...exemple("reglages-station"), ...exemple(nom.startsWith("enregistrements-") ? "enregistrements" : nom), ...exemple(nom)};
  api["/api/setup/ports"]={ports:[],add:false};
  api["/api/login"]={configured:true,logged_in:nom!=="connexion"};
  api["/api/maintenance"]={active:false};
  api["/api/osnma"]={settings:{actif:false},chains:[]};
  if (cas === "probleme") {
    const incidents = {"accueil":"accueil-panne", "reglages-appairage":"reglages-appairage-refuse",
      "diagnostics-acces":"diagnostics-acces-coupe"};
    Object.assign(api, exemple(incidents[nom] || "accueil-alerte"));
    api["/api/status"].health = "error";
    if (nom.startsWith("reglages")) {
      const sortie = api["/api/status"].pipelines[0]?.outputs?.[0];
      if (sortie) sortie.state = "error";
    }
  }
  if (nom === "systeme-maj") {
    api["/api/vigie/maj"].offer = null;
    const echec = cas === "probleme";
    api["/api/update/online"] = {state:echec ? "failed" : "idle", checked_ms:cas==="neuve" ? 0 : 1796549000000,
      error:echec ? "signature" : null, supported:true, daily:true, offer:null};
  }
  api["/api/status"].logged_in = true;
  if (cas==="un" || cas==="neuve" || cas==="trois") {
    const n = {un:1,neuve:0,trois:3}[cas];
    for (const v of Object.values(api)) {
      if (Array.isArray(v?.pipelines)) v.pipelines = v.pipelines.slice(0,n);
    }
    api["/api/vigie"].receivers = n;
    if (n<3) {
      delete api["/api/pairing/poll"];
      if(api["/api/vigie/reglages"]?.pairing)api["/api/vigie/reglages"].pairing.flow=null;
    }
    if (!n) Object.assign(api["/api/status"],{hubs:[],hub:null,hub_notices:[]});
  }
  return api;
}
// Le relevé s'effectue à l'entrée et à la sortie du rangement des cartes,
// avant l'ajout d'écouteurs. Une commande perdue ou renommée est une erreur.
function observer() {
  const ranger = VigieVue.ranger;
  const elements = source => {
    const t = document.createElement("template");
    t.innerHTML = source;
    return Array.from(t.content.querySelectorAll("button,input,textarea,select,option,a,[role=switch],[role=alert],[role=status]"),
      x=>[x.tagName, x.getAttribute("href"), x.getAttribute("name"), x.getAttribute("type"), x.getAttribute("id"),
        x.getAttribute("value"), x.getAttribute("aria-label"), x.hasAttribute("disabled"), x.hasAttribute("checked"),
        JSON.stringify(x.dataset), x.textContent.trim()].join("|")).sort();
  };
  window.controles=0;
  VigieVue.ranger = function (nom,lg,source) {
    const avant=elements(source), rendu=ranger.apply(this,arguments), apres=elements(rendu);
    if(JSON.stringify(avant)!==JSON.stringify(apres))throw Error("Champ, bouton ou message perdu sur "+nom);
    window.controles+=1+avant.length;
    return rendu;
  };
  const page=Vigie.page;
  Vigie.page=function(def){
    const contenu=def.contenu;
    def.contenu=function(lg,d,o){
      window.relire=o.rafraichir;
      return contenu.apply(this,arguments);
    };
    return page(def);
  };
}
async function verifier(browser,nom){
  const p=await browser.newPage({viewport:{width:1440,height:940},timezoneId:"Europe/Paris"});
  const erreurs=[], autonome=nom==="connexion" || nom==="mise-en-route";
  p.setDefaultTimeout(4500);
  p.on("pageerror", e=>erreurs.push(e.message));
  let etape,api,muet=false,vues=0,controles=0;
  const files=new Map();
  await p.clock.setFixedTime(new Date("2026-12-06T09:29:14Z"));
  await p.route("**/*",r=>{
    const u=new URL(r.request().url()),f=path.basename(u.pathname);
    if (u.hostname!=="127.0.0.1" || (r.request().method()!=="GET" && u.pathname!=="/api/pairing/poll"))return r.abort();
    const cle=u.pathname+u.search in api ? u.pathname+u.search : u.pathname;
    if (u.pathname.startsWith("/api/"))return muet?r.abort():api[cle]===undefined?
      r.fulfill({status:404,json:{}}):r.fulfill({json:api[cle]});
    if (f==="pages.js")return r.fulfill({contentType:"text/javascript",body:"var VIGIE_PAGES="+JSON.stringify(html)});
    const file=path.join(u.pathname.includes("/polices/")?path.resolve(base,"../vigie/polices"):ui,f);
    if(!fs.existsSync(file))return r.fulfill({status:404,body:""});
    if(!files.has(file)){
      let body=fs.readFileSync(file);
      if(f==="presentation.js")body=body.toString()+"\n;("+observer.toString()+")();";
      files.set(file,{body,contentType:({js:"text/javascript",html:"text/html; charset=utf-8",css:"text/css",woff2:"font/woff2"})[path.extname(f).slice(1)]});
    }
    return r.fulfill(files.get(file));
  });
  await p.addInitScript(()=>{localStorage.setItem("rtkc.lang","fr");localStorage.setItem("rtkc.animations","off");});
  try {
    for(const cas of ["normal","probleme","neuve","un","trois","muet"]){
      etape=cas;
      api=reponses(nom,cas);
      muet=false;
      await p.goto("http://127.0.0.1/vigie/"+nom+".html");
      await p.waitForFunction(()=>window.controles>0);
      if(cas==="muet"){
        muet=true;
        if (autonome) await p.evaluate(()=>window.dispatchEvent(new Event("offline")));
        else await p.evaluate(()=>window.relire());
        await p.locator(autonome?".valeurs-anciennes":".stale").first().waitFor({state:"attached"});
      }
      for(const lg of ["fr","en"]){
        await p.evaluate(l=>document.querySelector("[data-lang]:not([hidden]) [data-act="+l+"]").click(),lg);
        await p.locator('[data-lang="'+lg+'"] main').waitFor({state:"attached"});
        for(const width of [1440,390]){
          await p.setViewportSize({width,height:width===1440?930:844});
          const n=await p.evaluate(()=>{
            const app=document.querySelector("[data-lang]:not([hidden]) .app");
            if (!app.classList.contains("autonome") && !app.querySelector(".tabs a.on")) throw Error("Onglet actif absent");
            if (app.querySelectorAll(".save").length>1) throw Error("Deux barres");
            for (const palette of ["clair","sombre","daltonien"]){
              app.classList.toggle("light",palette!=="sombre");
              app.classList.toggle("cb",palette==="daltonien");
              if(document.documentElement.scrollWidth>innerWidth) throw Error("Débordement "+innerWidth+" "+palette);
            }
            return 3;
          });
          vues+=n;
        }
      }
      if (cas==="normal" && nom==="accueil") {
        const courbes=p.locator("[data-lang=en] .jour details.pli");
        assert.equal(await courbes.evaluate(x=>x.open),false);
        await courbes.locator("summary").click();
        assert.equal(await courbes.evaluate(x=>x.open),true);
        controles+=2;
      }
      if (cas==="normal" && nom==="reglages") {
        const scope=p.locator("[data-lang=en] main");
        const ouvrir=async sel=>scope.locator(sel).first().evaluate(x=>{x.closest("details").open=true;});
        await ouvrir("[data-edit]");
        await scope.locator("[data-edit]").first().click();
        const sortie=scope.locator("[data-form=sortie]");
        await sortie.waitFor();
        assert.equal(await sortie.evaluate(x=>x.previousElementSibling.querySelector("[data-edit]")!==null),true);
        const msm=sortie.locator("[data-msm]");
        await msm.uncheck();
        assert.equal(await sortie.locator('[data-f="rtcm-1074"]').isChecked(),false);
        await msm.check();
        assert.equal(await sortie.locator('[data-f="rtcm-1127"]').isChecked(),true);
        await sortie.locator('[data-f="rtcm-1074"]').evaluate(x=>x.click());
        assert(await msm.evaluate(x=>x.indeterminate));
        const arp='[data-k$="antenna_height_m"]';
        await ouvrir(arp);
        assert((await scope.innerText()).includes("ARP height (m)"));
        await scope.locator(arp).fill("2.30");
        await scope.locator(arp).blur();
        assert.equal(await scope.locator(".save [data-ra=enregistrer]").count(),1);
        assert.equal(await scope.locator(".save [data-ra=annuler]").count(),1);
        controles+=7;
      }
      controles+=await p.evaluate(()=>window.controles);
      assert.deepEqual(erreurs,[],nom+" "+cas);
    }
    console.log(nom,vues,"vues",controles,"contrôles");
    assert.equal(vues,72);
  } catch(e) {throw Error([nom,etape,erreurs.join(" "),e.message].join(" · "));}
  finally {await p.close();}
}
async function main(){
  const browser=await chromium.launch({executablePath:process.env.CSP_CHROME||undefined});
  const pages=process.argv.slice(2);
  if(!pages.length)pages.push(...html.filter(f=>fs.readFileSync(path.join(ui,f),"utf8").includes("presentation.js")).map(f=>f.slice(0,-5)));
  const erreurs=[];
  try{for(const nom of pages){try{await verifier(browser,nom);}catch(e){erreurs.push(e.message);console.error(e.message);}}}
  finally{await browser.close();}
  assert.deepEqual(erreurs,[]);
}
main().catch(e=>{console.error(e.message);process.exitCode=1;});

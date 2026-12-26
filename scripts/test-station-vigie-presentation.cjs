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
            const nav=app.querySelector(".subs");
            if(nav && (nav.scrollWidth>nav.clientWidth+1 || nav.scrollLeft ||
              Array.from(nav.querySelectorAll("a")).some(x=>x.getBoundingClientRect().right>innerWidth+1)))
              throw Error("Sous-onglet hors de l’écran");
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
    // Vérifier les gestes réels sans l’ouverture automatique des volets
    // employée par les essais consacrés aux formulaires.
    let lecture=0;
    const charger=async (hash="")=>{
      muet=false;
      api=reponses(nom,"normal");
      await p.goto("http://127.0.0.1/vigie/"+nom+".html?lecture="+(++lecture)+hash);
      await p.waitForFunction(()=>window.controles>0);
    };
    const visible=p.locator("[data-lang]:not([hidden]) main");
    if (nom==="reglages") {
      etape="suppression et volets";
      await charger();
      const retirer=visible.locator("[data-ra=retirerRx]");
      const rouge=()=>retirer.evaluate(x=>{
        const style=getComputedStyle(x), couleur=style.getPropertyValue("--err").trim();
        const temoin=document.createElement("span");
        temoin.style.color=couleur; x.append(temoin);
        const meme=getComputedStyle(temoin).color===style.backgroundColor;
        temoin.remove();
        return meme;
      });
      const resume=retirer.locator("xpath=ancestor::details[1]/summary");
      await resume.click();
      assert.equal(await rouge(),false,"suppression neutre au repos");
      await retirer.click();
      assert.equal(await retirer.getAttribute("data-confirme"),"1");
      assert(await rouge(),"seule la confirmation devient rouge");
      controles+=3;
    }
    if (["reglages","systeme","systeme-recepteurs"].includes(nom)) {
      etape="conserver les volets";
      await charger();
      const plis=visible.locator("details.pli");
      const n=await plis.count();
      assert(n>1,"volets présents");
      const choix=()=>plis.evaluateAll(xs=>xs.map(x=>x.open));
      await plis.first().locator(":scope > summary").click();
      const ouvert=await choix();
      assert(ouvert[0] && ouvert.includes(false),"choix distincts");
      await p.evaluate(()=>window.relire());
      assert.deepEqual(await choix(),ouvert,"relecture");
      muet=true;
      await p.evaluate(()=>window.relire());
      await visible.locator(".stale").first().waitFor({state:"attached"});
      assert.deepEqual(await choix(),ouvert,"coupure");
      muet=false;
      await p.evaluate(()=>window.relire());
      await visible.locator(".stale").first().waitFor({state:"detached"});
      assert.deepEqual(await choix(),ouvert,"retour");
      await p.evaluate(()=>document.querySelector("[data-lang=fr] [data-act=en]").click());
      await p.locator("[data-lang=en] main").waitFor();
      assert.deepEqual(await choix(),ouvert,"changement de langue");
      controles+=6;
    }
    if (nom==="systeme-maj") {
      etape="ancre du programme";
      await charger("#programme");
      const cible=visible.locator("#programme");
      const vue=()=>cible.evaluate(x=>x.getBoundingClientRect().top>=-1 && x.getBoundingClientRect().top<innerHeight);
      assert(await vue(),"le programme est visible à l’arrivée");
      await p.evaluate(()=>{window.scrollTo(0,0);return window.relire();});
      assert.equal(await p.evaluate(()=>scrollY),0,"aucun retour forcé vers l’ancre");
      await p.evaluate(()=>window.dispatchEvent(new Event("hashchange")));
      assert(await vue(),"nouvelle arrivée sur la même destination");
      controles+=3;
    }
    if (nom==="accueil") {
      etape="message du hub et alertes locales";
      await charger();
      api["/api/vigie"].pipelines[0].label="Récepteur".repeat(18);
      api["/api/agents"].diagnoses=["Local 1","Local 2"].map(title=>({title,level:"warning",chains:["toit"],actions:[]}));
      api["/api/status"].hub_notices=[{kind:"message",chain:"toit",level:"info",message:"Bonjour",seq:8}];
      await p.evaluate(()=>window.relire());
      const haut=visible.locator("section.reponse");
      const lien=haut.locator('[data-aller="diagnostics.html"]');
      assert.match(await lien.innerText(),/2 alertes/);
      assert.equal(await haut.locator('a[href="#avis-hub"]').count(),0);
      assert(await p.evaluate(()=>document.documentElement.scrollWidth<=innerWidth),"nom long");
      api["/api/status"].hub_notices[0].level="critical";
      await p.evaluate(()=>window.relire());
      assert.equal(await lien.count(),1,"conserver les diagnostics");
      assert.equal(await haut.locator('a[href="#avis-hub"]').count(),1,"montrer l’avis urgent");
      controles+=5;
    }
    assert.deepEqual(erreurs,[],nom+" "+etape);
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

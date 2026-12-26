// SPDX-License-Identifier: AGPL-3.0-or-later
"use strict";
const fs=require("fs"),path=require("path"),assert=require("node:assert/strict");
const {chromium}=require("playwright-core");
const root=path.join(__dirname,"../c_port/"),ui=root+"station-reseau/vigie/";
const now=Date.parse("2026-12-06T09:29:14Z"),captures=process.env.CAPTURES;
function fixture(page){
 const text=fs.readFileSync(root+"station-reseau/tests/vigie/"+page+".json","utf8");
 return JSON.parse(text.replaceAll("Ferme des Quatre-Vents","Base du Verger").replaceAll("2.8.1","1.0.0").replaceAll("2.8.0","1.0.0-rc.2").replace(/QVN([TSE])/g,"VRG$1").replaceAll("127.0.0.1:8443","hub.example")).api;
}
const moved={kind:"moved",level:"warning",enu:[.024,0,.008],neighbours:3,measured_at:now-240000,since:now-22754000};
const corrected={kind:"corrected",level:"warning",old:[47.21836412,-.61294785,87.412],new:[47.21836396,-.61294749,87.423],enu:[.032,0,.011],adopted:true,source:"auto-check",declared:true,outputs:3,align:true,since:now-1874000};
const quarantine={...moved,kind:"quarantine",level:"critical",reason:"moved",enu:[.086,0,.041],measured_at:now-3194000,since:now-2894000};
const message={kind:"message",level:"info",seq:8,message:"Entretien le 8 décembre de 6 h à 7 h. Le hub ne recevra pas votre base. Rien à faire.",since:now-8054000};
const samples=[
 ["1-accueil-position-corrigee",[corrected]],["2-accueil-antenne-semble-bougee",[moved]],
 ["3-accueil-quarantaine",[quarantine]],["4-accueil-message-operateur",[message]],
 ["5-accueil-plusieurs",[quarantine,corrected,message]],["6-pas-touche",[moved]],
 ["14-accueil-mesure-trop-vieille",[{...moved,kind:"unknown",level:"unknown",measured_at:now-11400000}]],
 ["15-accueil-regle",[{kind:"settled",level:"settled"}]],
 ["27-accueil-message-urgent",[{...message,level:"critical"}]],
 ["28-accueil-ppp",[{...moved,kind:"ppp"}]],
 ["16-accueil-correction-envoyee",[{...corrected,level:"info",sent_at:now-494000,align:false}]]
];
async function run(cases,configure){
 const b=await chromium.launch({executablePath:process.env.CSP_CHROME||undefined});
 let total=0;
 try{
 for(const [name,notices,page="accueil"] of cases)for(const lg of ["fr","en"])for(const [w,t] of [[1440,"clair"],[1440,"sombre"],[390,"clair"],[320,"clair"]]){
 const p=await b.newPage({viewport:{width:w,height:w>900?900:844},timezoneId:"Europe/Paris",locale:lg==="en"?"en-GB":"fr-FR"});
 p.setDefaultTimeout(4500);await p.clock.setFixedTime(new Date(now));
 const api={...fixture("etat-position"),...fixture(page)},st=api["/api/status"],posts=[],errors=[];
 st.logged_in=true;st.hub_notices=notices.map(x=>({chain:"toit",hub:"https://hub.example",instance:"test",read_key:"4:test:toit",...x}));
 st.hubs=[{pipeline:"toit",resources:{position_check:{body:{suggested_delta_basis:"hub_reference",suggested_delta_enu_m:corrected.enu,methods:{rtk_links:[12.4,18.7,31].map((n,j)=>({status:"fixed",reference:"VOIS"+(1+j),baseline_km:n,offset_enu_m:[.025,0,-.009]}))}}}}}];
 api["/api/agents"].diagnoses=st.hub_notices.filter(x=>x.kind!=="message"&&["warning","critical"].includes(x.level)).map(x=>({level:x.level,title:x.kind==="quarantine"?"Toit nord en quarantaine":x.kind==="corrected"?"Écart avec la référence du hub":"Écart de position sur Toit nord",class:"position.hub_offset",chains:["toit"],actions:[],since_utc:"2026-12-06T08:41:00Z"}));
 if(lg==="en")api["/api/vigie"].pipelines[0].label="North roof";
 const validate=configure&&configure(api,name,lg);
 p.on("pageerror",e=>errors.push(e.message));
 await p.route("**/*",route=>{
   const req=route.request(),u=new URL(req.url()),f=path.basename(u.pathname);
   if(u.hostname!=="127.0.0.1")return route.abort();
   if(req.method()==="POST"){posts.push([u.pathname,req.postDataJSON()]);return route.fulfill({json:{}})}
   if(u.pathname.startsWith("/api/"))return api[u.pathname]===undefined?route.fulfill({status:404,json:{}}):route.fulfill({json:api[u.pathname]});
   if(f==="pages.js")return route.fulfill({contentType:"text/javascript",body:"var VIGIE_PAGES="+JSON.stringify(fs.readdirSync(ui).filter(x=>x.endsWith(".html")))});
   const file=u.pathname.includes("/polices/")?root+"vigie/polices/"+f:ui+f;
   return fs.existsSync(file)?route.fulfill({path:file}):route.fulfill({status:404,body:""});
 });
 await p.addInitScript(([l,t])=>{localStorage.setItem("rtkc.lang",l);localStorage.setItem("rtkc.theme",t==="clair"?"light":"dark");localStorage.setItem("rtkc.animations","off")},[lg,t]);
 const base="http://127.0.0.1/vigie/",scope=p.locator('[data-lang="'+lg+'"]');
 await p.goto(base+page+".html");
 const home=scope.locator("main > .avis");
 if(notices.length){
  await home.waitFor();assert.equal(await home.count(),1);
  assert(await home.evaluate(el=>!el.previousElementSibling));
  if(name==="3-accueil-quarantaine"||name==="5-accueil-plusieurs"||name.startsWith("27-")||name.startsWith("28-")){
    const label=notices.length+(lg==="fr"?" en cours":" active");
    assert.equal(await scope.locator("section.p").getByText(label,{exact:true}).count(),1,label);
  }
  if(notices.length>1){await home.locator('a[href="#alertes"]').click();assert.equal(await scope.locator("section.p#alertes .avis").count(),2)}
 }
 if(name.startsWith("6-")){await home.locator('[href*="verifier-"]').click();await scope.locator(".suite").waitFor();assert.equal(await home.count(),0)}
 await scope.locator("main section").first().waitFor();
 await p.evaluate(()=>document.fonts.ready);
 assert.deepEqual(errors,[],name);
 assert(await p.evaluate(()=>document.documentElement.scrollWidth<=document.documentElement.clientWidth),name+" "+lg+" "+w);
 assert(await scope.locator(".ab:visible").evaluateAll(els=>els.every(e=>e.getBoundingClientRect().height>=43.5)));
 assert.equal(posts.length,0);
 if(captures&&w>=390)await p.screenshot({path:path.join(captures,name+"-"+w+"-"+t+(lg==="en"?"-en":"")+".png"),fullPage:page!=="accueil"||name.startsWith("5-")});
 if(validate)await validate(p,scope,posts);
 if(name.startsWith("1-")||name.startsWith("2-")){
   await home.locator(name.startsWith("1-")?'[href*="correction-"]':'[href*="moyenne-"]').click();
   await scope.locator(".voile").waitFor();assert.equal(posts.length,0);
 }
 if(name.startsWith("4-")){
   st.hub_notices[0].message="<img onerror>";await p.reload();await home.waitFor();
   assert((await home.textContent()).includes("<img onerror>"));assert.equal(await home.locator("img").count(),0);
   await Promise.all([p.waitForResponse(r=>r.request().method()==="POST"),home.locator("[data-read]").press("Enter")]);
   assert.deepEqual(posts,[["/api/vigie/settings",{hub_read:{"4:test:toit":8}}]]);
 }
 await p.close();total++;
 }
 console.log(total,"vues OK");
 }finally{await b.close()}
}
module.exports={run};
if(require.main===module)run(samples).catch(e=>{console.error(e);process.exitCode=1});

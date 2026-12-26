// SPDX-License-Identifier: AGPL-3.0-or-later
var MiseEnLigne=(function(){
 "use strict";
 var A=AvisStation,S=VigieSys,b=A.b,ico=A.ico;
 function esc(x){return String(x==null?"":x).replace(/&/g,"&amp;").replace(/</g,"&lt;").replace(/>/g,"&gt;").replace(/"/g,"&quot;")}
 function intro(lg,d,def){
   if(!d.page.online)return def;
   var auto=((d.page.hist||{}).prefs||{}).maj_auto;
   return auto&&auto!=="jamais"?(lg==="fr"?"L’installation automatique concerne uniquement les offres du hub.":"Only hub offers may be installed automatically."):A.tx("maj",lg)("intro");
 }
 function carte(lg,d,offre){
   var p=d.page,o=p.online;
   if(!o)return offre(lg,d);
   var m=A.tx("maj",lg),en=lg==="en",running=(p.upd||{}).version||"—",r=o.offer,hub=(p.hist||{}).offer;
   var card=function(t,sub,x){return S.card("down",t,sub,'<div class="pile-maj">'+x+'</div>',"c7")};
   var para=function(t){return "<p>"+esc(t)+"</p>"};
   if(o.container)return (hub&&hub.version?offre(lg,d):"")+card(en?"Container":"Conteneur","",para(m("cont")));
   if(o.supported===false)return offre(lg,d);
   var i=["","downloading","verifying","trying","restarting","confirming"].indexOf(o.state);
   var search=o.state==="failed"&&o.search_failed,err=o.state==="failed"&&!search,v=r?r.version:running;
   var bottom='<div class="mbas"><button type="button" class="tg" data-daily aria-pressed="'+(!!o.daily)+'"><span style="flex:1;text-align:left">'+esc(m("jour"))+"<small>"+esc(m("jour_x"))+'</small></span><span class="k" aria-hidden="true"></span></button>'+b(m("chercher"),0,"data-search"+(o.state==="checking"?" disabled":""),"retry")+"</div>";
   if(o.checked_ms)bottom+=para(m("cherche_le",{q:new Date(o.checked_ms).toLocaleString(en?"en-GB":"fr-FR")}));
   var why=({interrupted:en?"Check interrupted.":"Recherche interrompue.",
     retained:en?"This version is still in use or reserved for recovery.":"Cette version est en service ou conservée pour le retour automatique.",
     signature:en?"Signature refused.":"Signature refusée.",rate:en?"GitHub request limit reached.":"Limite de requêtes GitHub atteinte.",
     size:en?"Incomplete or oversized file.":"Fichier incomplet ou trop grand.",timeout:en?"Time limit exceeded.":"Délai dépassé.",
     redirect:en?"Download address refused.":"Adresse de téléchargement refusée."})[o.error];
   if(search)bottom+='<p role="status"><small>'+esc((en?"Could not check. ":"Recherche impossible. ")+(why||(en?"GitHub is unreachable.":"GitHub est injoignable.")))+"</small></p>";
   if(err&&o.error==="signature")i=2;
   var failure="";
   if(i>0){
     var steps=[1,2,3,4,5].map(function(n){
       var state=n<i?"fait":n===i?(err?"echec":"encours"):"avenir";
       var small=n===i&&!err&&[1,4,5].includes(n)?"<small>"+esc(m("n"+n,{v:o.previous||running}))+"</small>":"";
       return '<li class="'+state+'"'+(n===i?' aria-current="step"':"")+'><span class="pn">'+(state==="fait"?ico("check",22):state==="echec"?ico("stop",22):n)+"</span><span><b>"+esc(m("s"+n))+"</b>"+small+'</span><span class="pe">'+esc(m(state))+"</span></li>";
     }).join("");
     var progress=card(err?m("e_t"):m("cours_t",{v:v}),err?"":m("cours_m",{i:i}),
       (err?para(m("e_sig",{v:running})):"")+'<ol class="pas" role="status">'+steps+"</ol>"+(!err&&i>=4?para(m("couper")):""));
     if(!err)return progress;
     failure=progress;
   }
   var t=o.checked_ms?m("aucune_t"):m("jamais_t"),body="",meta="";
   if(o.state==="checking")return card(en?"Checking…":"Recherche en cours…","",bottom);
   if(o.state==="done")t=m("ok",{v:running});
   if(err&&!failure){
     t=m("e_t");var cause=({changed:en?"The offer changed. Check again.":"L’offre a changé. Relancez la recherche.",
      disk:en?"Check the free disk space.":"Vérifiez la place libre sur le disque.",
      trial:en?"The new program failed its trial.":"L’essai du programme a échoué.",
      interrupted:en?"Update interrupted. Version "+running+" is still running.":"La mise à jour a été interrompue, la version "+running+" reste en service."})[o.error];
     body+=para(cause||why||m(o.error==="rollback"?"e_retour":"e_net",{v:running}));
     failure=card(t,"",body);
     body="";
   }
   if(hub&&hub.version&&(!r||o.prefer_hub)){
     return failure+offre(lg,d).replace(/<\/section>\s*$/,bottom+"</section>");
   }
   if(r){
     t=m("t",{v:v});meta=o.published_at?m("meta",{d:new Date(o.published_at).toLocaleDateString(en?"en-GB":"fr-FR")}):"";
     if(r.severity!=="normal")body+='<div class="avis critique" style="--c:var(--err)">'+ico("stop",22)+'<div class="ac"><div class="at"><span class="an">'+esc(A.tx("avis",lg)("critique"))+"</span><strong>"+esc(m(r.severity==="security"?"b_securite":"b_grave",{v:v}))+"</strong></div></div></div>";
     body+="<ul>"+r.notes[lg].map(function(x){return "<li>"+esc(x)+"</li>"}).join("")+"</ul>"+para(m("service",{v:running})+" "+m("effet",{v:running}))+"<div>"+b(m("bouton"),1,"data-install","down")+"</div>";
   }
   if(search&&!r)t=en?"Update check":"Recherche de mise à jour";
   if(err&&!r)return failure+bottom;
   return failure+card(t,meta,body+bottom);
 }
 var timer;
 function brancher(main,d,o){
   var online=d.page.online,lg=o.langue(),m=A.tx("maj",lg);
   clearTimeout(timer);
   if(!online)return;
   if(["checking","downloading","verifying","trying","restarting","confirming"].includes(online.state))timer=setTimeout(function(){o.rafraichir()},2000);
   function send(url,data,button){
     button.disabled=true;
     o.api(url,{methode:"POST",corps:data}).then(function(){o.rafraichir()},function(e){
       button.disabled=false;S.ouvrir(o,S.resultatHtml("err",m("e_t"),S.message(e),S.fermerBtn(lg,true)));
     });
   }
   var daily=main.querySelector("[data-daily]"),check=main.querySelector("[data-search]"),install=main.querySelector("[data-install]");
   if(daily)daily.onclick=function(){send("/api/vigie/settings",{update_check_daily:!online.daily},daily)};
   if(check)check.onclick=function(){send("/api/update/online/check",{},check)};
   if(install)install.onclick=function(){
     var offer=online.offer;
     S.ouvrir(o,S.fenetreHtml(m("conf_t",{v:offer.version}),"<p>"+esc(m("effet",{v:d.page.upd.version}))+"</p>",S.annulerBtn(lg)+S.btn(m("bouton"),"down","solid","var(--G)"," data-ok")),function(dlg){
       dlg.querySelector("[data-ok]").onclick=function(ev){
         S.fermer(o,false);
         send("/api/update/online/install",{version:offer.version,sha256:offer.sha256},ev.currentTarget);
       };
     });
   };
 }
 return {intro:intro,carte:carte,brancher:brancher};
})();

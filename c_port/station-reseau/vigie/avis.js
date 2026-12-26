// SPDX-License-Identifier: AGPL-3.0-or-later
var AvisStation=(function(){
 "use strict";
 var TX={
avis:{
 critique:["Critique","Critical"],regarder:["À regarder","To check"],info:["Information","Information"],inconnu:["Inconnu","Unknown"],regle:["Réglé","Settled"],nouvelle:["Nouvelle version","New version"],
 du_hub:["Source : {hub}","Source: {hub}"],recu:["reçu {q}","received {q}"],autre1:["et 1 autre","and 1 more"],autres:["et {n} autres","and {n} more"],
 corr_t:["Le hub a corrigé la position de {base}","The hub corrected the position of {base}"],
 corr_x:["La Station envoie encore l'ancienne position, à tous ses casters ({n}).","The Station still sends the old position, to all its casters ({n})."],
 corr_anc:["Ancienne, encore envoyée","Old, still sent"],corr_nouv:["Nouvelle, retenue par le hub","New, kept by the hub"],corr_ecart:["Écart","Difference"],
 corr_auto:["Corrigée {q}, par le contrôle automatique du hub.","Corrected {q}, by the hub's automatic check."],
 corr_main:["Corrigée {q}, par un opérateur, sur le hub.","Corrected {q}, by an operator, on the hub."],
 corr_inconnu:["Corrigée {q}. Auteur non précisé par le hub.","Corrected {q}. Author not given by the hub."],
 corr_b:["Aligner ma Station","Align my Station"],corr_pas:["Position tenue par le récepteur : corrigez-la dans le récepteur.","Position held by the receiver: correct it in the receiver."],
 corr_diff_t:["La Station et le hub n'ont pas la même position pour {base}","The Station and the hub do not have the same position for {base}"],
 corr_att:["Correction envoyée {q}. Le hub la contrôle ; ne la refaites pas.","Correction sent {q}. The hub is checking it; do not send it again."],
 corr_grand:["Écart de plus de 30 cm : vérifiez d'abord que la Station et le hub utilisent le même repère (RGF93 ou ITRF2020).","Difference of more than 30 cm: first check that the Station and the hub use the same frame (RGF93 or ITRF2020)."],
 dimension:["{h} à l'horizontale, {v} en hauteur","{h} horizontally, {v} in height"],
 bouge_t:["L'antenne de {base} semble avoir bougé","The antenna of {base} seems to have moved"],
 bouge_x:["Environ {ecart}. Signalé {q}.","About {ecart}. Reported {q}."],
 bouge_rtk:["Mesuré par RTK avec {n} bases voisines, dernière mesure {age}.","Measured by RTK with {n} neighbouring bases, last measurement {age}."],
 bouge_1_t:["Écart à surveiller sur {base}","Offset to watch on {base}"],bouge_1_x:["Une seule base voisine le mesure : l'écart peut venir d'elle.","Only one neighbouring base measures it: the offset may come from that base."],
 bouge_ppp_t:["Écart vu par le PPP sur {base}","Offset seen by PPP on {base}"],bouge_ppp_x:["Calcul par satellites (PPP), sans base voisine pour le confirmer.","Satellite computation (PPP), with no neighbouring base to confirm it."],
 oui:["Je l'ai déplacée","I moved it"],non:["Je n'y ai pas touché","I did not touch it"],
 quar_t:["{base} est en quarantaine : le hub ne la sert plus aux rovers","{base} is in quarantine: the hub no longer serves it to rovers"],
 quar_moved:["Raison : l'antenne semble avoir bougé. Dernier écart mesuré : {ecart}, avec {n} bases voisines, {q}.","Reason: the antenna seems to have moved. Last offset measured: {ecart}, with {n} neighbouring bases, {q}."],
 quar_autre:["Raison donnée par le hub : {raison}.","Reason given by the hub: {raison}."],quar_sans:["La Station ne connaît pas la raison. Demandez-la à son opérateur.","The Station does not know the reason. Ask its operator."],
 quar_x:["Le hub ne la reçoit plus : son opérateur doit la remettre en service. Vos autres casters reçoivent toujours la position d'avant.","The hub no longer receives it: its operator must put it back in service. Your other casters still receive the previous position."],
 quar_fin:["{base} est de nouveau servie par le hub.","{base} is served by the hub again."],
 msg_t:["Message de l'opérateur du hub","Message from the hub operator"],lu:["J'ai lu","Got it"],
 vieux_t:["On ne sait plus si l'antenne de {base} a bougé","Whether the antenna of {base} moved is no longer known"],
 vieux_x:["Le hub voyait un écart, mais sa dernière mesure date de {age}.","The hub saw an offset, but its last measurement is {age} old."],
 quar_vieux_t:["On ne sait plus si le hub sert {base}","Whether the hub serves {base} is no longer known"],
 quar_vieux_x:["Le hub ne répond plus. Dernier état connu : quarantaine, il y a {d}.","The hub no longer answers. Last known state: quarantine, {d} ago."],
 voir_pos:["Voir la position","See the position"],
 regle_x:["Position alignée. La Station et le hub ont la même.","Position aligned. The Station and the hub have the same one."],
 il_y_a:["il y a {d}","{d} ago"],base_de:["la base {nom}","base {nom}"],
},
suite:{
 titre:["Vérifiez votre antenne","Check your antenna"],
 intro:["Le hub mesure un écart alors que vous n'y avez pas touché. Un mât ou une fixation peut bouger seul : vent, choc, sol qui travaille.","The hub measures an offset although you did not touch it. A mast or a mount can move on its own: wind, impact, shifting ground."],
 mesures:["Ce que mesure le hub","What the hub measures"],col:[["Mesure avec","Distance","Horizontal","Hauteur"],["Measured with","Distance","Horizontal","Height"]],ppp:["PPP, sans voisine","PPP, no neighbour"],
 accord:["{n} bases voisines, dernière mesure {age}.","{n} neighbouring bases, last measurement {age}."],
 a_voir:["À regarder sur place","To check on site"],
 e1:["La fixation, le mât et son support tiennent.","The mount, the mast and its support hold firm."],
 e2:["L'antenne et sa hauteur sont celles des réglages : {ant}, {h}.","The antenna and its height match the settings: {ant}, {h}."],
 e3:["Rien n'a été changé autour : toiture, câble, obstacle.","Nothing changed around it: roof, cable, obstacle."],
 bouge_t:["Quelque chose a bougé","Something moved"],bouge_x:["Refixez l'antenne, puis demandez au hub de mesurer sa nouvelle position (24 h).","Fix the antenna again, then ask the hub to measure its new position (24 h)."],bouge_b:["Demander une moyenne","Ask for an average"],
 place_t:["Tout est en place","Everything is in place"],place_x:["Ne changez rien. L'avertissement part seul si l'écart disparaît. S'il reste demain, parlez-en à l'opérateur du hub.","Change nothing. The warning goes away by itself if the offset does. If it is still there tomorrow, talk to the hub operator."],place_b:["Voir l'écart mesuré","See the measured offset"],
 rien:["Rien n'a été modifié dans la Station.","Nothing was changed in the Station."],fermer:["Fermer","Close"],
},
maj:{b_normale:["Version {v} disponible.","Version {v} available."],b_securite:["Version {v} : corrige une faille de sécurité.","Version {v}: fixes a security flaw."],b_grave:["Version {v} : corrige un défaut grave.","Version {v}: fixes a serious defect."],
 b_voir:["Voir la mise à jour","See the update"],
 intro:["Les nouvelles versions viennent de GitHub ou du hub. Rien ne s'installe sans votre accord.","New versions come from GitHub or from the hub. Nothing is installed without your approval."],
 t:["Version {v} disponible","Version {v} available"],meta:["publiée le {d}","published on {d}"],service:["En service : {v}.","Running: {v}."],
 effet:["La diffusion s'arrête un moment au redémarrage. La version {v} est gardée : la Station y revient seule si la nouvelle ne marche pas.","Broadcasting stops for a moment during the restart. Version {v} is kept: the Station goes back to it by itself if the new one does not work."],
 bouton:["Mettre à jour","Update"],chercher:["Chercher maintenant","Check now"],cherche_le:["Dernière recherche : {q}.","Last check: {q}."],
 jour:["Chercher une fois par jour","Check once a day"],jour_x:["Interroge GitHub. Prévient seulement, n'installe rien.","Asks GitHub. Only notifies, installs nothing."],
 conf_t:["Mettre à jour vers la {v} ?","Update to {v}?"],annuler:["Annuler","Cancel"],
 cours_t:["Mise à jour vers la {v}","Updating to {v}"],cours_m:["étape {i} sur 5","step {i} of 5"],
 s1:["Téléchargement depuis GitHub","Download from GitHub"],s2:["Contrôle de la signature","Signature check"],s3:["Essai du nouveau programme","Trial of the new program"],s4:["Installation et redémarrage","Installation and restart"],s5:["Contrôle après redémarrage","Check after restart"],
 fait:["fait","done"],encours:["en cours","in progress"],avenir:["à venir","to come"],echec:["échec","failed"],
 n1:["Quelques minutes selon votre connexion. La base diffuse normalement.","A few minutes depending on your connection. The base broadcasts normally."],
 n4:["La page se reconnecte seule.","The page reconnects by itself."],
 n5:["La confirmation peut prendre jusqu’à une quinzaine de minutes. En cas d’échec, retour automatique à la {v}.","Confirmation may take up to 15 minutes. On failure the Station goes back to {v} automatically."],
 couper:["Ne coupez pas le courant.","Do not cut the power."],
 e_t:["La mise à jour n'a pas été faite","The update was not done"],e_sig:["La signature du fichier est mauvaise : il a été refusé. La {v} continue de tourner, rien n'a changé.","The file signature is wrong: it was refused. {v} keeps running, nothing changed."],
 e_net:["GitHub ne répond pas. La {v} continue de tourner. Réessayez plus tard, ou installez depuis un fichier, plus bas.","GitHub does not answer. {v} keeps running. Try again later, or install from a file, below."],
 e_retour:["La nouvelle version ne marchait pas : la Station est revenue seule à la {v}.","The new version did not work: the Station went back to {v} by itself."],
 reessayer:["Réessayer","Try again"],ok:["Version {v} installée et confirmée.","Version {v} installed and confirmed."],
 aucune_t:["Vous avez la dernière version","You have the latest version"],
 jamais_t:["Pas encore cherché","Not checked yet"],
 cont:["Station en conteneur : la mise à jour se fait en changeant d'image.","Station in a container: update by changing the image."],
}};
 var esc=function(s){return String(s==null?"":s).replace(/&/g,"&amp;").replace(/</g,"&lt;").replace(/>/g,"&gt;").replace(/"/g,"&quot;")};
 var I={warn:'<path d="M12 3.5 22 20H2z"/><path d="M12 10v4.5M12 17.2v.3"/>',stop:'<path d="M8.2 3h7.6L21 8.2v7.6L15.8 21H8.2L3 15.8V8.2z"/><path d="M12 7.5v5.5M12 16v.3"/>',info:'<circle cx="12" cy="12" r="9"/><path d="M12 11v5.500M12 7.500v.3"/>',down:'<path d="M12 3v12M7 10.500l5 5 5-5M4 20.500h16"/>',check:'<circle cx="12" cy="12" r="9"/><path d="m8 12.500 2.800 2.800L16.200 9.500"/>',inc:'<circle cx="12" cy="12" r="9"/><path d="M9.500 9.500a2.500 2.500 0 1 1 3.500 2.300c-.7.300-1 .8-1 1.700M12 16.500v.3"/>',retry:'<path d="M20 11a8 8 0 1 0-2.300 6.300M20 5v6h-6"/>',arrow:'<path d="M5 12h14M13 6l6 6-6 6"/>'};
 var ico=function(n,s,c){return '<svg aria-hidden="true" width="'+s+'" height="'+s+'" viewBox="0 0 24 24" fill="none" style="stroke:'+(c||"currentColor")+';flex:none" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">'+I[n]+"</svg>"};
 var L=function(lg){return lg==="en"?1:0};
 var tx=function(g,lg){return function(k,o){var x=TX[g][k];if(!x)throw new Error(g+"."+k);return x[L(lg)].replace(/\{(\w+)\}/g,function(m,n){return o&&o[n]!==undefined?o[n]:m}).replace(/ ([:;?!»])/g,"\u00a0$1").replace(/« /g,"«\u00a0").replace(/(\d) (cm|km|m|min|h)\b/g,"$1\u00a0$2")}};
 var NIV={critique:["stop","var(--err)"],regarder:["warn","var(--orange)"],info:["info","var(--ink2)"],inconnu:["inc","var(--mut)"],regle:["check","var(--ok)"],nouvelle:["down","#D9A800"]};
 var b=function(t,plein,at,ic){return '<button type="button" class="ab'+(plein?" plein":"")+'" '+(at||"")+">"+(ic?ico(ic,18):"")+esc(t)+"</button>"};
 var lien=function(t,h){return '<a class="ab" href="'+h+'">'+esc(t)+ico("arrow",16)+"</a>"};
 function avis(lg,o){var t=tx("avis",lg),n=NIV[o.niv];
  return '<section class="avis '+o.niv+'" role="'+(o.niv==="critique"?"alert":"status")+'" style="--c:'+n[1]+'"><span class="ai">'+ico(n[0],26)+'</span><div class="ac"><div class="at"><span class="an">'+esc(t(o.niv))+"</span><strong>"+esc(o.titre)+"</strong></div>"+(o.lignes||[]).map(function(x){return "<p>"+esc(x)+"</p>"}).join("")+(o.corps||"")+
  (o.pied||o.autres?'<p class="ap">'+esc(o.pied||"")+(o.autres?(o.pied?" · ":"")+'<a href="#alertes">'+esc(o.autres===1?t("autre1"):t("autres",{n:o.autres}))+"</a>":"")+"</p>":"")+"</div>"+(o.boutons?'<div class="abs">'+o.boutons+"</div>":"")+"</section>"}

 function age(t,lg){
  if(!t||t>Date.now())return "—";
  var s=Math.floor((Date.now()-t)/1000);
  return s<60?s+" s":s<3600?Math.floor(s/60)+" min":Math.floor(s/3600)+" h "+String(Math.floor(s/60)%60).padStart(2,"0");
 }
 function date(t,lg){
  if(!t)return "—";
  var d=new Date(t),en=L(lg),locale=en?"en-GB":"fr-FR";
  var day=d.toDateString()===new Date().toDateString()?(en?"today":"aujourd'hui"):(en?"on ":"le ")+d.toLocaleDateString(locale,{day:"numeric",month:"short"});
  return day+(en?" at ":" à ")+d.toLocaleTimeString(locale,{hour:"2-digit",minute:"2-digit"});
 }
 function cm(x,lg){return Vigie.nombre(x*100,lg,1)+"\u00a0cm"}
 function draw(lg,d,x,others){
  var st=d.status||{},t=tx("avis",lg),k=x.kind,en=L(lg);
  var ps=(d.vigie||{}).pipelines||[],p=ps.find(function(y){return y.id===x.chain})||{};
  var base=p.label||p.mountpoint||x.chain,rx="r"+(1+(st.pipelines||[]).findIndex(function(y){return y.id===x.chain}));
  var niv=({critical:"critique",warning:"regarder",info:"info",unknown:"inconnu",settled:"regle",update:"nouvelle"})[x.level]||"inconnu";
  var pos="etat-position.html#",link=lien(t("voir_pos"),pos+rx);
  var pair='<a class="ab plein" href="'+pos+'moyenne-'+rx+'">'+esc(t("oui"))+'</a>'+lien(t("non"),pos+"verifier-"+rx);
  var a=x.enu||[],h=cm(Math.hypot(a[0],a[1]),lg),u=(a[2]>0?"+":"")+cm(a[2],lg);
  var dim=a.length?t("dimension",{h:h,v:u}):"—";
  var o={niv:niv,autres:others,boutons:link,lignes:[],pied:x.hub?t("du_hub",{hub:x.hub.replace(/^https?:\/\//,"")}):""};
  if(k==="update"){
    var m=tx("maj",lg);
    o.titre=m(x.severity==="security"?"b_securite":x.severity==="serious"?"b_grave":"b_normale",{v:x.version});
    o.lignes=[(x.notes[lg]||[]).join(" ")];o.boutons=lien(m("b_voir"),"systeme-maj.html");
  }else if(k==="advice"){
    o.titre=en?"Stream advice":"Conseil sur le flux";o.lignes.push(x.message);
    o.boutons=lien(en?"See links":"Voir les liaisons","etat-liaisons.html");
  }else if(k==="message"){
    o.titre=t("msg_t");o.lignes.push(x.message);
    o.pied+=" · "+t("recu",{q:date(x.since,lg)});
    o.boutons=!st.logged_in?lien(en?"Sign in":"Se connecter","connexion.html?retour=accueil.html"):x.read_key?b(t("lu"),false,'data-read="'+esc(x.read_key)+'" data-seq="'+esc(x.seq)+'"'):"";
  }else if(k==="settled"){
    o.titre=x.reason==="quarantine"?t("quar_fin",{base:base}):t("regle_x");o.boutons="";
  }else if(k==="quarantine"){
    o.titre=t(x.level==="unknown"?"quar_vieux_t":"quar_t",{base:base});
    if(x.level==="unknown")o.lignes.push(t("quar_vieux_x",{d:age(x.fetched_ms,lg)}));
    else{
      o.lignes.push(x.reason==="moved"&&x.measured_at?t("quar_moved",{ecart:dim,n:x.neighbours,q:date(x.measured_at,lg)}):
          x.reason?t("quar_autre",{raison:x.reason}):t("quar_sans"),t("quar_x"));
      if(x.reason==="moved")o.boutons=pair;
      if(x.since)o.pied+=" · "+t("recu",{q:date(x.since,lg)});
    }
  }else if(k==="corrected"){
    o.titre=t(x.adopted?"corr_t":"corr_diff_t",{base:base});
    if(x.block_reason==="frame")o.lignes.push(en?"The reference frames differ. Check the Station and hub settings.":"Les repères sont différents. Vérifiez ceux de la Station et du hub.");
    else if(x.block_reason==="pending"&&!x.sent_at)o.lignes.push(en?"Waiting for a new hub check.":"En attente d’un nouveau contrôle du hub.");
    if(x.sent_at&&x.block_reason!=="frame")o.lignes.push(t("corr_att",{q:date(x.sent_at,lg)}));
    else{
      if(x.declared&&x.outputs)o.lignes.push(t("corr_x",{n:x.outputs}));
      if(!x.declared)o.lignes.push(t("corr_pas"));
      if(x.large)o.lignes.push(t("corr_grand"));
      if(x.ref_frame)o.lignes.push((en?"Reference frame":"Repère")+" · "+x.ref_frame);
      if(x.adopted)o.pied=t(/^auto-/.test(x.source)?"corr_auto":/^(manual|ppp|réseau|network)$/.test(x.source)?"corr_main":"corr_inconnu",{q:date(x.since,lg)})+" "+(x.by&&!/^(watch|regles|operator)$/i.test(x.by.trim())?x.by+" · ":"")+o.pied;
      if(x.align)o.boutons='<a class="ab plein" href="'+pos+'correction-'+rx+'">'+esc(t("corr_b"))+'</a>'+link;
      function f(label,vals){return "<div><span>"+esc(t(label))+"</span>"+vals.map(function(z){return "<b>"+esc(z)+"</b>"}).join("")+"</div>"}
      function coords(y){return [Vigie.nombre(Math.abs(y[0]),lg,8)+"° "+(y[0]<0?"S":"N"),Vigie.nombre(Math.abs(y[1]),lg,8)+"° "+(y[1]<0?(en?"W":"O"):"E"),Vigie.nombre(y[2],lg,3)+" m"]}
      o.corps='<div class="af">'+(st.logged_in&&x.old&&x.new?f("corr_anc",coords(x.old))+f("corr_nouv",coords(x.new)):"")+f("corr_ecart",[h+(en?" horizontally":" à l’horizontale"),u+(en?" in height":" en hauteur")])+"</div>";
    }
  }else if(k==="unknown"){
    o.titre=t("vieux_t",{base:base});o.lignes.push(x.measured_at&&Date.now()-x.measured_at>600000?t("vieux_x",{age:age(x.measured_at,lg)}):en?"The measurements are inconclusive.":"Les mesures ne permettent pas de conclure.");
  }else if(k==="moved"){
    o.titre=t("bouge_t",{base:base});o.boutons=pair;
    o.lignes.push(t("bouge_x",{ecart:dim,q:date(x.since,lg)})+" "+t("bouge_rtk",{n:x.neighbours,age:t("il_y_a",{d:age(x.measured_at,lg)})}));
  }else if(k==="watch"||k==="ppp"){
    var key=k==="watch"?"bouge_1":"bouge_ppp";o.titre=t(key+"_t",{base:base});o.lignes.push(dim+". "+t(key+"_x"));
  }else{return ""}
  return avis(lg,o);
 }
 var seen=[],settled=null,until=0;
 function notices(d){
   var st=d.status||{},items=st.hub_notices||[];
   if(!Array.isArray(items))return [];
   if(!items.length){
     seen=seen.filter(function(x){
       var hub=(st.hubs||[]).find(function(h){return h.pipeline===x.chain&&h.url===x.hub});
       var r=hub&&hub.resources&&hub.resources.status,age=r&&st.now_ms-r.fetched_ms;
       if(r&&age>=0&&age<1000*r.stale_after_s&&r.body&&["active","degraded","normal"].includes(r.body.state)){
         settled={kind:"settled",level:"settled",chain:x.chain,reason:"quarantine"};until=Date.now()+60000;return false;
       }
       return true;
     });
     if(settled&&Date.now()<until)return [settled];
   }else{seen=items.filter(function(n){return n.kind==="quarantine"})}
   return items;
 }
 function bandeau(lg,d){var l=notices(d);return l.length?draw(lg,d,l[0],l.length-1):""}
 function autres(lg,d){var l=notices(d);return l.length<2?"":l.slice(1).map(function(x){return draw(lg,d,x,0).replace('class="avis ','class="avis secondaire ')}).join("")}
 function brancher(main,d,o){
  main.querySelectorAll("[data-read]").forEach(function(el){el.onclick=function(){
    var read=Object.create(null);read[el.dataset.read]=Number(el.dataset.seq);el.disabled=true;
    o.api("/api/vigie/settings",{methode:"POST",corps:{hub_read:read}}).then(function(){o.rafraichir()},function(){
      el.disabled=false;
      var msg=el.parentNode.querySelector("[role=alert]")||document.createElement("span");
      msg.setAttribute("role","alert");
      msg.textContent=document.documentElement.lang==="en"?"Could not save. Try again.":"Lecture non enregistrée. Réessayez.";
      el.parentNode.appendChild(msg);
    });
  }});
 }
 function suite(lg,d,id){
  var s=tx("suite",lg),en=L(lg),col=TX.suite.col[en];
  var hub=((d.status||{}).hubs||[]).find(function(x){return x.pipeline===id})||{};
  var methods=((((hub.resources||{}).position_check||{}).body||{}).methods)||{};
  var lines=(Array.isArray(methods.rtk_links)?methods.rtk_links:[]).concat(methods.ppp||[]);
  var r=lines.filter(function(x){return x&&x.status==="fixed"&&Array.isArray(x.offset_enu_m)&&x.offset_enu_m.length===3&&x.offset_enu_m.every(Number.isFinite)}).map(function(x){
    var a=x.offset_enu_m;return [x.reference||s("ppp"),Number.isFinite(x.baseline_km)?Vigie.nombre(x.baseline_km,lg,1)+" km":"—",cm(Math.hypot(a[0],a[1]),lg),cm(a[2],lg)]});
  var p=(((d.page||{}).position||{}).pipelines||[]).find(function(x){return x.id===id})||{};
  var x=notices(d).find(function(z){return z.chain===id&&z.measured_at})||{};
  var et=function(k,o){return "<li>"+esc(s(k,o))+"</li>"};
  return '<div class="voile"><div class="dlg suite" role="dialog" aria-modal="true" aria-label="'+esc(s("titre"))+'"><h2>'+esc(s("titre"))+"</h2><p>"+esc(s("intro"))+"</p><h3>"+esc(s("mesures"))+'</h3><table><thead><tr>'+col.map(function(x){return "<th>"+esc(x)+"</th>"}).join("")+"</tr></thead><tbody>"+r.map(function(x){return "<tr>"+x.map(function(y,i){return "<td>"+esc(y)+"</td>"}).join("")+"</tr>"}).join("")+'</tbody></table><p class="pt">'+esc(s("accord",{n:x.neighbours||"—",age:tx("avis",lg)("il_y_a",{d:age(x.measured_at,lg)})}))+"</p><h3>"+esc(s("a_voir"))+"</h3><ul>"+et("e1")+et("e2",{ant:p.antenna||"—",h:Number.isFinite(p.antenna_height_m)?Vigie.nombre(p.antenna_height_m,lg,2)+" m":"—"})+et("e3")+'</ul><div class="deux"><div><h3>'+esc(s("bouge_t"))+"</h3><p>"+esc(s("bouge_x"))+"</p>"+b(s("bouge_b"),1,"data-ask")+"</div><div><h3>"+esc(s("place_t"))+"</h3><p>"+esc(s("place_x"))+"</p>"+b(s("place_b"),0,"data-fermer")+'</div></div><div class="pied"><span class="pt" style="flex:1 1 200px">'+esc(s("rien"))+"</span>"+b(s("fermer"),0,"data-fermer")+"</div></div></div>"}
 return {ico:ico,b:b,bandeau:bandeau,autres:autres,brancher:brancher,suite:suite,tx:tx};
})();

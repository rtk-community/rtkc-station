// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Réglages », sous-onglet « Appairage ». Design : dessins
// reglages-appairage.html (demande en attente), -debut (pas encore relié), -refuse (refusée), -relie
// (reliée) ; générateur appairage.py. Une seule page : l'état affiché est celui de la Station.
//   - Demande en cours : /api/vigie/reglages (pairing.flow : code, chaînes, temps restant ; avec une
//     session) puis POST /api/pairing/poll toutes les 3 s (pending, refused, expired, done…).
//   - Ce que voit le hub : ce que la station envoie avec la demande (pairing.previews, calculé par
//     la Station comme pour la vraie demande : position arrondie à 0,01°, récepteur, point de
//     montage proposé), le nom et la version de la station. L'adresse vue par le hub n'est connue
//     que du hub : « inconnue ».
//   - Reliée : liaisons au hub de station.toml (/api/settings : hub_link ; /api/vigie/reglages :
//     clé présente, droits accordés, empreinte SHA-256 de l'autorité du hub) ; date tirée du journal
//     des réglages (« liaison appairée … »). Le code comparé et l'heure du redémarrage ne sont connus
//     que de la page qui a suivi l'appairage (gardés le temps de la session du navigateur).
// Écritures : POST /api/pairing/start {url, pipeline, pipelines, replace}, /api/pairing/cancel,
// /api/pairing/restart ; partie ajoutée : recherche du hub (GET /api/pairing/discover), options
// d'une liaison (hub_set : télémétrie, mises à jour du récepteur), retrait (hub_remove), mises à
// jour de la station par le hub (hub_station_updates).
/* global VigieVue, Vigie, VR */
(function () {
  "use strict";
  var esc = VR.esc;
  var CLE = "vigie.appairage";
  var suivi = null; // minuterie de l'interrogation (3 s)
  var trouves = null; // résultat de la recherche du hub
  var versDebut = false; // « Relier à un autre hub » : formulaire de départ
  var viserRemplacement = location.hash === "#remplacement", redessiner;
  window.addEventListener("hashchange", function () {
    viserRemplacement = location.hash === "#remplacement";
    if (viserRemplacement && redessiner) { redessiner(); }
  });
  var echecDemande = null;
  var envoi = false; // le hub n'a pas encore confirmé la demande
  var T = {
    fr: {
      h1: "Appairage avec le hub", sous: "Relier un récepteur au hub, comme on appaire un appareil : la station envoie une demande, l'administrateur du hub vérifie le code et accepte. Aucun fichier à modifier.",
      cAttente: "En attente de l'administrateur", cDebut: function (n) { return "Récepteur " + n + " pas encore relié"; }, cRefus: function (m) { return "Refusée" + (m ? " : " + m : ""); },
      cExpire: "Demande expirée", cRelies: function (n) { return n > 1 ? n + " récepteurs reliés" : "1 récepteur relié"; },
      rx: function (n, l) { return "Récepteur " + n + (l ? " · " + l : ""); },
      enCours: function (r) { return "Demande en cours · " + r; }, envoyee: function (h) { return "envoyée à " + h; },
      codeL: "Code à comparer", codeAria: function (c) { return "Code à comparer : " + c.replace(/-/g, "").split("").join(" "); },
      codeTxt1: "Sur le hub, l'administrateur voit la demande dans ", codeB: "Bases › Appairages", codeTxt2: ". Il compare ce code avant d'accepter. Vous pouvez aussi le lui lire au téléphone.",
      reste: function (m, s) { return "Temps restant : " + m + " minutes " + s + " sur 10"; }, valable: "demande valable 10 min", expire: function (m, s) { return "expire dans " + m + " min " + (s < 10 ? "0" : "") + s; },
      annuler: "Annuler la demande", ou: "Où en est la demande", ouEtait: "Où en était la demande", verifie: "vérifié toutes les 3 s",
      etapes: "Étapes de l'appairage", e1: "Demande envoyée", e2: "Code affiché des deux côtés", e3: "Accord de l'administrateur du hub", e4: "Réglages reçus, station relancée",
      fait: "fait :", enCoursE: "en cours :", aVenir: "à venir :", refuseE: "refusé :",
      fermer: "Gardez cette page ouverte pour que la station reçoive la réponse du hub.",
      remplacer: function (ids, url) { return "Remplacer la liaison de " + ids + " par celle de " + url + " ?"; },
      voit: "Ce que voit le hub", voitMeta: "envoyé avec la demande", station: "Station", base: "Base proposée", recepteur: "Récepteur", position: "Position approchée",
      logiciel: "Logiciel", adresseVue: "Adresse vue par le hub", inconnue: "inconnue (seul le hub la voit)", sansPos: "non envoyée (position non déclarée)",
      voitNote: "La position est arrondie à 0,01° (1 km environ). Aucun mot de passe n'est envoyé.",
      pourquoi: "Pourquoi un code ?", p1a: "La station et le hub calculent chacun ce code de leur côté. S'il est ", p1b: "le même", p1c: " sur les deux écrans, la station parle au bon hub.",
      p2: "S'il est différent, l'administrateur ne doit pas accepter : un autre appareil s'est peut-être glissé entre les deux. La station n'enregistre la liaison que si la réponse du hub correspond à sa demande.",
      relier: "Relier un récepteur au hub", recepteurL: "Récepteur", nomBase: "Nom de base proposé", nomBaseHint: "Calculé par la station d'après le récepteur ; le hub peut en choisir un autre.",
      adresse: "Adresse du hub", adresseHint: "Donnée par l'administrateur du réseau (adresse IP ou nom).", port: "Port",
      envoiPosTxt: "Si la position est déclarée, la demande inclut la position arrondie à 1 km pour aider à reconnaître la base.",
      aucune: "Aucune demande envoyée", envoi: "Envoi de la demande…", envoyer: "Envoyer la demande",
      relierB: "Relier au hub", comment: "Comment ça se passe",
      commentTxt: "Comptez quelques minutes, selon la disponibilité de l'administrateur. Sans réponse, la demande expire au bout de 10 min ; on peut la relancer.",
      refusee: function (r) { return "Demande refusée · " + r; }, refuseeA: function (h) { return "refusée à " + h; }, expiree: function (r) { return "Demande expirée · " + r; },
      parAdmin: "Refusée par l'administrateur du hub", motif: function (m) { return "Motif : « " + m + " »"; }, sansMotif: "Aucun motif donné par le hub.",
      expTitre: "Sans réponse de l'administrateur", expTxt: "La demande a expiré au bout de 10 min.",
      rienChange: "Rien n'a été changé sur la station. Corrigez ce que demande l'administrateur, puis relancez : un nouveau code sera calculé.",
      relancer: "Relancer la demande", abandonner: "Abandonner",
      relie: function (r) { return r + " relié au hub"; }, valide: "Validée par l'administrateur", valideAuto: "Validée automatiquement par le hub", enregistree: "Liaison enregistrée",
      codeCompare: function (c, h) { return "Code comparé : " + c + "." + (h ? " La station a redémarré à " + h + "." : ""); },
      codeInconnu: "Code comparé : inconnu (appairage suivi depuis une autre page ou avant l'ouverture de celle-ci).",
      hub: "Hub", baseL: "Base", cle: "Clé d'accès de la station", cleGardee: "•••••••• (gardée sur la station)", cleAucune: "aucune", empreinte: "Empreinte du certificat du hub", aucuneAc: "aucune autorité enregistrée",
      refaire: "Refaire l’appairage", autreHub: "Relier à un autre hub",
      peut: "Ce que le hub peut faire", peutMeta: "accordé à l'appairage", d1: "Lire l'état de la station (télémétrie)", d2: "Recevoir les rapports d'erreur", d3: "Recevoir l'antenne et la position déclarées",
      d4: "Planifier les mises à jour de la station", d5: "Mettre à jour le récepteur", oui: "oui", non: "non", peutNote: "La mise à jour du récepteur n'est jamais accordée d'office.",
      table: "Récepteurs et hub", aucunHub: "aucun hub", th: ["N°", "Récepteur", "Base", "Liaison au hub", "Depuis", ""], reliee: "Reliée", attente: "En attente", refuseeT: "Refusée", pasReliee: "Pas encore reliée",
      inconnu: "inconnu", ajd: function (h) { return "aujourd'hui " + h; }, libre: function (n, m) { return m - n > 0 ? (m - n > 1 ? (m - n) + " emplacements libres" : "Un emplacement libre") + " : " + n + (n > 1 ? " récepteurs branchés sur " : " récepteur branché sur ") + m + "." : "Aucun emplacement libre : " + n + " récepteurs sur " + m + "."; },
      // partie ajoutée
      plus: "Autres réglages de l'appairage", chercher: "Chercher le hub sur le réseau local", trouve: function (l) { return l.length ? "Trouvé : " + l.join(", ") + "." : "Aucun hub trouvé sur le réseau local : donnez son adresse."; },
      options: function (r) { return "Liaison de " + r; }, tele: "Envoyer la télémétrie (état, diagnostics)", majRx: "Mises à jour du récepteur sur ordre du hub", optEnr: "Enregistrer la liaison", retirer: "Retirer la liaison",
      majSt: "Mises à jour de la station planifiées par le hub", majStTxt: "La station lit le plan du hub, vérifie la signature et bascule dans sa fenêtre ; jamais sans plan.",
      avec: "Relier aussi dans la même demande", confirmer: function (x) { return "Confirmer : " + x + " ?"; }, connexion: "Connectez-vous pour voir et suivre une demande en cours.",
      sauve: "Liaison enregistrée : la station redémarre (2 s).", confirmation: "Liaison enregistrée ; la confirmation au hub n'a pas abouti : relance de la confirmation…"
    },
    en: {
      h1: "Pairing with the hub", sous: "Link a receiver to the hub, like pairing a device: the station sends a request, the hub administrator checks the code and accepts. No file to edit.",
      cAttente: "Waiting for the administrator", cDebut: function (n) { return "Receiver " + n + " not linked yet"; }, cRefus: function (m) { return "Refused" + (m ? ": " + m : ""); },
      cExpire: "Request expired", cRelies: function (n) { return n > 1 ? n + " receivers linked" : "1 receiver linked"; },
      rx: function (n, l) { return "Receiver " + n + (l ? " · " + l : ""); },
      enCours: function (r) { return "Request in progress · " + r; }, envoyee: function (h) { return "sent at " + h; },
      codeL: "Code to compare", codeAria: function (c) { return "Code to compare: " + c.replace(/-/g, "").split("").join(" "); },
      codeTxt1: "On the hub, the administrator sees the request in ", codeB: "Bases › Pairings", codeTxt2: ". They compare this code before accepting. You can also read it to them over the phone.",
      reste: function (m, s) { return "Time left: " + m + " minutes " + s + " of 10"; }, valable: "request valid for 10 min", expire: function (m, s) { return "expires in " + m + " min " + (s < 10 ? "0" : "") + s; },
      annuler: "Cancel the request", ou: "Request progress", ouEtait: "Where the request stood", verifie: "checked every 3 s",
      etapes: "Pairing steps", e1: "Request sent", e2: "Code shown on both sides", e3: "Hub administrator's approval", e4: "Settings received, station restarted",
      fait: "done:", enCoursE: "in progress:", aVenir: "to come:", refuseE: "refused:",
      fermer: "Keep this page open so the station can receive the hub’s reply.",
      remplacer: function (ids, url) { return "Replace the link for " + ids + " with " + url + "?"; },
      voit: "What the hub sees", voitMeta: "sent with the request", station: "Station", base: "Proposed base", recepteur: "Receiver", position: "Approximate position",
      logiciel: "Software", adresseVue: "Address seen by the hub", inconnue: "unknown (only the hub sees it)", sansPos: "not sent (position not declared)",
      voitNote: "The position is rounded to 0.01° (about 1 km). No password is sent.",
      pourquoi: "Why a code?", p1a: "The station and the hub each compute this code on their side. If it is ", p1b: "the same", p1c: " on both screens, the station is talking to the right hub.",
      p2: "If it differs, the administrator must not accept: another device may have slipped in between. The station only saves the link if the hub's answer matches its request.",
      relier: "Link a receiver to the hub", recepteurL: "Receiver", nomBase: "Proposed base name", nomBaseHint: "Computed by the station from the receiver; the hub may choose another.",
      adresse: "Hub address", adresseHint: "Given by the network administrator (IP address or name).", port: "Port",
      envoiPosTxt: "If a position is declared, the request includes the position rounded to 1 km to help identify the base.",
      aucune: "No request sent", envoi: "Sending request…", envoyer: "Send the request",
      relierB: "Link to the hub", comment: "How it works",
      commentTxt: "Allow a few minutes, depending on the administrator. Without an answer, the request expires after 10 min; it can be sent again.",
      refusee: function (r) { return "Request refused · " + r; }, refuseeA: function (h) { return "refused at " + h; }, expiree: function (r) { return "Request expired · " + r; },
      parAdmin: "Refused by the hub administrator", motif: function (m) { return "Reason: “" + m + "”"; }, sansMotif: "No reason given by the hub.",
      expTitre: "No answer from the administrator", expTxt: "The request expired after 10 min.",
      rienChange: "Nothing was changed on the station. Fix what the administrator asks, then send again: a new code will be computed.",
      relancer: "Send the request again", abandonner: "Give up",
      relie: function (r) { return r + " linked to the hub"; }, valide: "Approved by the administrator", valideAuto: "Approved automatically by the hub", enregistree: "Link saved",
      codeCompare: function (c, h) { return "Code compared: " + c + "." + (h ? " The station restarted at " + h + "." : ""); },
      codeInconnu: "Code compared: unknown (pairing followed from another page or before this one was opened).",
      hub: "Hub", baseL: "Base", cle: "Station access key", cleGardee: "•••••••• (kept on the station)", cleAucune: "none", empreinte: "Hub certificate fingerprint", aucuneAc: "no authority saved",
      refaire: "Pair again", autreHub: "Link to another hub",
      peut: "What the hub may do", peutMeta: "granted at pairing", d1: "Read the station state (telemetry)", d2: "Receive error reports", d3: "Receive the declared antenna and position",
      d4: "Schedule station updates", d5: "Update the receiver", oui: "yes", non: "no", peutNote: "Receiver updates are never granted by default.",
      table: "Receivers and hub", aucunHub: "no hub", th: ["No.", "Receiver", "Base", "Hub link", "Since", ""], reliee: "Linked", attente: "Pending", refuseeT: "Refused", pasReliee: "Not linked yet",
      inconnu: "unknown", ajd: function (h) { return "today " + h; }, libre: function (n, m) { return m - n > 0 ? (m - n > 1 ? (m - n) + " free slots" : "One free slot") + ": " + n + (n > 1 ? " receivers connected out of " : " receiver connected out of ") + m + "." : "No free slot: " + n + " receivers out of " + m + "."; },
      plus: "Other pairing settings", chercher: "Look for the hub on the local network", trouve: function (l) { return l.length ? "Found: " + l.join(", ") + "." : "No hub found on the local network: give its address."; },
      options: function (r) { return "Link of " + r; }, tele: "Send telemetry (state, diagnostics)", majRx: "Receiver updates ordered by the hub", optEnr: "Save the link", retirer: "Remove the link",
      majSt: "Station updates scheduled by the hub", majStTxt: "The station reads the hub's plan, checks the signature and switches within its window; never without a plan.",
      avec: "Also link in the same request", confirmer: function (x) { return "Confirm: " + x + "?"; }, connexion: "Sign in to see and follow a request in progress.",
      sauve: "Link saved: the station restarts (2 s).", confirmation: "Link saved; the confirmation to the hub did not go through: retrying the confirmation…"
    }
  };

  function memo(v) { try { if (v) { sessionStorage.setItem(CLE, JSON.stringify(v)); } else { sessionStorage.removeItem(CLE); } } catch (e) { /* stockage refusé */ } }
  function souvenir() { try { return JSON.parse(sessionStorage.getItem(CLE) || "null"); } catch (e) { return null; } }
  function hm(ms, lg, sec) { var x = new Date(ms); return x.toLocaleTimeString(lg === "fr" ? "fr-FR" : "en-GB", sec ? { hour: "2-digit", minute: "2-digit", second: "2-digit" } : { hour: "2-digit", minute: "2-digit" }); }
  function jour(ms, lg) {
    var x = new Date(ms), n = new Date();
    if (x.toDateString() === n.toDateString()) { return T[lg].ajd(hm(ms, lg)); }
    return x.toLocaleDateString(lg === "fr" ? "fr-FR" : "en-GB", { day: "numeric", month: "short", year: "numeric" });
  }
  function hubHote(u) { return String(u || "").replace(/^https?:\/\//, "").replace(/\/$/, ""); }

  // État de la page, tiré des données.
  function etat(d) {
    var set = d.page.set, rx = VR.recepteurs(set);
    var rg = d.page.rg || {}, pr = rg.pairing || {}, flow = pr.flow, poll = d.page.poll;
    var s = { rx: rx, flow: flow, poll: poll, hubs: pr.hubs || [], previews: pr.previews || [], mem: souvenir() };
    if (flow && poll && poll.state) { s.vue = poll.state === "refused" ? "refused" : poll.state === "expired" ? "expired" : "pending"; } else if (flow) { s.vue = "pending"; }
    else if (versDebut) { s.vue = "debut"; }
    else if (s.mem && s.mem.etat === "done" && rx.some(function (q) { return q.hub_link; })) { s.vue = "relie"; }
    else if (rx.length && rx.every(function (q) { return q.hub_link; })) { s.vue = "relie"; } else { s.vue = "debut"; }
    var ids = flow ? flow.pipelines : s.mem && s.mem.pipelines ? s.mem.pipelines : null;
    var cible = ids ? rx.filter(function (q) { return ids.indexOf(q.id) >= 0; })[0] : null;
    if (!cible && s.vue === "relie") { cible = rx.filter(function (q) { return q.hub_link; }).slice(-1)[0]; }
    if (!cible) { cible = rx.filter(function (q) { return !q.hub_link; })[0] || rx[0]; }
    var choix = VR.brouillon["ap:rx"];
    if (s.vue === "debut" && choix) { cible = rx.filter(function (q) { return q.id === choix; })[0] || cible; }
    s.cible = cible;
    s.n = cible ? rx.indexOf(cible) + 1 : 1;
    return s;
  }
  function preview(s, id) { return s.previews.filter(function (p) { return p.pipeline === id; })[0] || {}; }
  function liaison(s, id) { return s.hubs.filter(function (h) { return h.pipeline === id; })[0] || null; }
  function depuis(d, id) {
    var j = (d.page.set.journal || []).filter(function (x) { return /liaison appairée/.test(x.what) && new RegExp("(^|[ ,])" + id.replace(/[.*+?^${}()|[\]\\]/g, "\\$&") + "([ ,;]|$)").test(x.what); })[0];
    return j ? Date.parse(j.at_utc) : null;
  }
  function baseDe(d, s, q) {
    var h = q.hub_link && hubHote(q.hub_link.url).split(":")[0];
    var o = h ? (q.outputs || []).filter(function (x) { return x.kind === "ntrip" && x.host === h; })[0] : null;
    if (o) { return o.mountpoint; }
    var m = (preview(s, q.id).mountpoints || [])[0];
    return m || "—";
  }

  // ---- éléments des dessins
  function etapes(t, lg, liste) {
    return '<ol aria-label="' + esc(t.etapes) + '" style="list-style:none;margin:0;padding:0">' + liste.map(function (e, i) {
      var rond, col;
      if (e.s === "fait") { col = "var(--ok)"; rond = "border:1.5px solid var(--ok);background:" + VR.a("var(--ok)", 12) + ";color:var(--okt)"; }
      else if (e.s === "attente") { col = "var(--warn)"; rond = "border:1.5px solid var(--warn);background:" + VR.a("var(--warn)", 12) + ";color:var(--warnt)"; }
      else if (e.s === "refus") { col = "var(--err)"; rond = "border:1.5px solid var(--err);background:" + VR.a("var(--err)", 12) + ";color:var(--errt)"; }
      else { rond = "border:1.5px solid var(--mut);background:transparent;color:var(--mut)"; }
      var ic = e.s === "fait" ? VR.ico("check", 15, col, 2.2) : e.s === "attente" ? VR.ico("clock", 15, col, 2.2) : e.s === "refus" ? VR.ico("stop", 15, col, 2.2)
        : "<span style=\"font:600 12px 'IBM Plex Mono',ui-monospace,monospace\">" + (i + 1) + "</span>";
      var sr = e.s === "fait" ? t.fait : e.s === "refus" ? t.refuseE : e.s === "attente" ? t.enCoursE : t.aVenir;
      var fort = e.s === "attente" || e.s === "refus";
      return '<li style="display:flex;gap:12px;align-items:center;padding:8px 0"><span class="sr" style="position:absolute;left:-9999px">' + esc(sr) + '</span><span style="width:28px;height:28px;border-radius:50%;flex:none;display:flex;align-items:center;justify-content:center;' +
        rond + '">' + ic + '</span><span style="flex:1;font-size:14px;color:' + (e.s === "fait" || fort ? "var(--ink)" : "var(--ink2)") + ";font-weight:" + (fort ? 600 : 400) + '">' + esc(e.t) +
        '</span><span style="font-family:' + VR.MONO + ';font-size:12px;color:var(--mut)">' + esc(e.h || "") + "</span></li>";
    }).join("") + "</ol>";
  }
  function code(t, c, petit) {
    var p = String(c || "").split("-");
    var bloc = function (x) { return '<span style="padding:10px 16px;border-radius:12px;background:var(--p2);border:1px solid var(--line)">' + esc(x) + "</span>"; };
    return '<div aria-label="' + esc(t.codeAria(c || "")) + '" style="display:flex;align-items:center;gap:10px;flex-wrap:wrap;' + (petit ? "margin-top:14px;font:600 22px/1 " + VR.MONO + ";letter-spacing:.08em;color:var(--mut)"
      : "font:600 clamp(30px,6vw,46px)/1 " + VR.MONO + ";letter-spacing:.08em;color:var(--ink)") + '">' + bloc(p[0] || "") + '<span aria-hidden="true" style="color:var(--mut)">–</span>' + bloc(p[1] || "") + "</div>";
  }
  function tableau(t, lg, d, s) {
    var ev = VR.etatHub(d.page.set, d.page.rgErreur);
    if (ev) { return VR.blocVide(ev, lg, d.page.rgErreur, "reglages-appairage.html", "c12"); }
    var max = (d.vigie && d.vigie.max_receivers) || 4;
    var hub = s.hubs.length ? hubHote(s.hubs[0].url) : s.flow && d.page.poll && d.page.poll.hub ? d.page.poll.hub : t.aucunHub;
    var lignes = s.rx.map(function (q, i) {
      var enDemande = s.flow && s.flow.pipelines.indexOf(q.id) >= 0;
      var chip, quand = "—", act;
      if (enDemande && (s.vue === "refused" || s.vue === "expired")) { chip = VR.chipc("err", s.vue === "expired" ? t.cExpire : t.refuseeT); quand = s.mem && s.mem.refus ? jour(s.mem.refus, lg) : "—"; act = [t.relancer, "relancer"]; }
      else if (enDemande) { chip = VR.chipc("warn", t.attente); quand = jour(Date.now() - (s.flow.ttl_ms - s.flow.remaining_ms), lg); act = [t.annuler, "annuler"]; }
      else if (q.hub_link) { var dj = depuis(d, q.id); chip = VR.chipc("ok", t.reliee); quand = dj ? jour(dj, lg) : t.inconnu; act = [t.refaire, "refaire:" + q.id]; }
      else { chip = VR.chipc("mut", t.pasReliee); act = [t.relierB, "choisir:" + q.id]; }
      return '<tr><td class="m">' + (i + 1) + "</td><td>" + esc(VR.libelle(d, q.id)) + '</td><td class="m">' + esc(baseDe(d, s, q)) + "</td><td>" + chip + '</td><td class="m">' + esc(quand) +
        '</td><td><a href="#" data-lien="' + esc(act[1]) + '" style="color:var(--ink);text-decoration:underline;text-underline-offset:3px">' + esc(act[0]) + "</a></td></tr>";
    }).join("");
    return VR.card("c12", VR.panelHead("hub", t.table, hub) + '<div class="tbl"><table style="min-width:640px"><thead><tr>' + t.th.map(function (x) { return "<th>" + esc(x) + "</th>"; }).join("") +
      "</tr></thead><tbody>" + lignes + "</tbody></table></div>" + VR.p(t.libre(s.rx.length, max), "margin:12px 0 0;font-size:13px;color:var(--mut)"));
  }

  function contenu(lg, d, o) {
    var t = T[lg], s = etat(d), q = s.cible;
    if (!q) { return VigieVue.sansRecepteur(lg, t.h1); }
    // L'index ouvre seulement le formulaire. Une demande en cours garde la priorité.
    if (viserRemplacement && !s.flow && !envoi) {
      var relie = q && q.hub_link ? q : s.rx.find(function (rx) { return rx.hub_link; });
      if (relie) {
        versDebut = true;
        VR.brouillon["ap:rx"] = VR.val("ap:rx", relie.id);
        VR.brouillon["ap:host"] = VR.val("ap:host", "");
        s = etat(d); q = s.cible;
      }
    }
    var nomRx = q ? t.rx(s.n, VR.libelle(d, q.id)) : t.rx(1, "");
    var chip, html = "";
    var flow = s.flow, poll = d.page.poll || {};
    if (s.vue === "pending") {
      chip = VR.chipc("warn", t.cAttente);
      var debut = Date.now() - (flow.ttl_ms - flow.remaining_ms), restMs = flow.remaining_ms, m = Math.floor(restMs / 60000), sec = Math.floor(restMs / 1000) % 60;
      var pv = preview(s, q ? q.id : "");
      html = VR.card("c7", VR.panelHead("hub", t.enCours(nomRx), t.envoyee(hm(debut, lg))) +
        '<div style="font-size:13px;color:var(--mut);margin-bottom:10px">' + esc(t.codeL) + "</div>" + code(t, flow.code, false) +
        '<p style="margin:16px 0 0;font-size:14.5px;line-height:1.6;color:var(--ink2)">' + esc(t.codeTxt1) + '<b style="color:var(--ink)">' + esc(t.codeB) + "</b>" + esc(t.codeTxt2) + "</p>" +
        '<div style="margin:18px 0 6px;height:6px;border-radius:3px;background:var(--line)" role="img" aria-label="' + esc(t.reste(m, sec)) + '"><div style="width:' + Math.round(100 * restMs / flow.ttl_ms) + '%;height:100%;border-radius:3px;background:var(--warn)"></div></div>' +
        '<div style="display:flex;justify-content:space-between;font-family:' + VR.MONO + ';font-size:12px;color:var(--mut)"><span>' + esc(t.valable) + "</span><span>" + esc(t.expire(m, sec)) + "</span></div>" +
        '<div style="display:flex;gap:10px;flex-wrap:wrap;margin-top:18px">' + VR.btn(t.annuler, "x", "sec", ' data-ra="annuler"') + "</div>") +
        VR.card("c5", VR.panelHead("clock", t.ou, t.verifie) + etapes(t, lg, [{ s: "fait", t: t.e1, h: hm(debut, lg, true) }, { s: "fait", t: t.e2, h: hm(debut, lg, true) }, { s: "attente", t: t.e3 }, { s: "", t: t.e4 }]) +
          VR.p(t.fermer, "margin:12px 0 0;font-size:13px;color:var(--mut);line-height:1.5")) +
        VR.card("c5", VR.panelHead("box", t.voit, t.voitMeta) + VR.kv(t.station, d.status && d.status.name || "—") + VR.kv(t.base, (pv.mountpoints || [])[0] || "—") +
          VR.kv(t.recepteur, (pv.receivers || [])[0] || "—") + VR.kv(t.position, typeof pv.lat === "number" ? VR.num(Math.abs(pv.lat), lg, 2) + "° " + (pv.lat >= 0 ? "N" : "S") + " · " + VR.num(Math.abs(pv.lon), lg, 2) + "° " + (pv.lon >= 0 ? "E" : (lg === "fr" ? "O" : "W")) : t.sansPos) +
          VR.kv(t.logiciel, d.status && d.status.version || "—") + VR.kv(t.adresseVue, t.inconnue) + VR.p(t.voitNote, "margin:12px 0 0;font-size:12.5px;color:var(--mut);line-height:1.5")) +
        VR.card("c7", VR.panelHead("eye", t.pourquoi) + '<p style="margin:0 0 14px;font-size:14px;color:var(--ink2);line-height:1.6">' + esc(t.p1a) + '<b style="color:var(--ink)">' + esc(t.p1b) + "</b>" + esc(t.p1c) + "</p>" +
          VR.p(t.p2, "margin:0;font-size:14px;color:var(--ink2);line-height:1.6"));
    } else if (s.vue === "refused" || s.vue === "expired") {
      var dec = poll.decision || {}, motif = dec.reason || dec.message || "";
      var refusA = s.mem && s.mem.refus ? s.mem.refus : Date.now();
      var debut2 = Date.now() - (flow.ttl_ms - flow.remaining_ms);
      // la pastille ne passe pas à la ligne ; un motif long la faisait déborder à 360 px. Elle ne
      // reprend donc qu'un motif court (comme le dessin) ; le motif entier est dans la carte, juste
      // dessous.
      chip = s.vue === "refused" ? VR.chipc("err", t.cRefus(motif.length <= 24 ? motif : "")) : VR.chipc("err", t.cExpire);
      html = VR.card("c7", VR.panelHead("stop", s.vue === "refused" ? t.refusee(nomRx) : t.expiree(nomRx), t.refuseeA(hm(refusA, lg))) +
        '<div style="padding:14px 16px;border-radius:12px;border:1px solid ' + VR.a("var(--err)", 40) + ";background:" + VR.a("var(--err)", 8) + ';margin-bottom:16px"><div style="font-weight:600;color:var(--errt);margin-bottom:4px">' +
        esc(s.vue === "refused" ? t.parAdmin : t.expTitre) + '</div><div style="font-size:14px;color:var(--ink);line-height:1.55">' + esc(s.vue === "refused" ? (motif ? t.motif(motif) : t.sansMotif) : t.expTxt) + "</div></div>" +
        VR.p(t.rienChange, "margin:0 0 14px;font-size:14px;color:var(--ink2);line-height:1.6") + '<div class="fg fg2">' +
        VR.fd({ label: t.nomBase, value: (preview(s, q ? q.id : "").mountpoints || [])[0] || "", ro: true, hint: t.nomBaseHint }) +
        VR.fd({ label: t.adresse, value: VR.val("ap:url", s.mem && s.mem.url ? hubHote(s.mem.url) : ""), k: "ap:url" }) + "</div>" +
        (s.vue === "refused" ? '<p><a class="repere-lien" href="reglages-station.html">' +
          (lg === "fr" ? "Vérifier le nom de la station et du récepteur" : "Check the station and receiver names") + "</a></p>" : "") +
        '<div style="display:flex;gap:10px;flex-wrap:wrap;margin-top:18px">' + VR.btn(t.relancer, "retry", "pri", ' data-ra="relancer"') + VR.btn(t.abandonner, "x", "sec", ' data-ra="annuler"') + "</div>") +
        VR.card("c5", VR.panelHead("clock", t.ouEtait) + etapes(t, lg, [{ s: "fait", t: t.e1, h: hm(debut2, lg, true) }, { s: "fait", t: t.e2, h: hm(debut2, lg, true) }, { s: "refus", t: t.e3 }, { s: "", t: t.e4 }]) + code(t, flow.code, true));
    } else if (s.vue === "relie") {
      var n = s.rx.filter(function (x) { return x.hub_link; }).length, li = q ? liaison(s, q.id) : null, mem = s.mem && s.mem.etat === "done" ? s.mem : null, dj = q ? depuis(d, q.id) : null;
      chip = VR.chipc("ok", t.cRelies(n));
      html = VR.card("c7", VR.panelHead("check", t.relie(nomRx), mem ? jour(mem.at, lg) : dj ? jour(dj, lg) : t.inconnu) +
        '<div style="display:flex;align-items:center;gap:14px;margin-bottom:16px"><span style="width:48px;height:48px;border-radius:50%;display:flex;align-items:center;justify-content:center;background:' + VR.a("var(--ok)", 14) + ';color:var(--okt)">' +
        VR.ico("check", 26, "var(--ok)", 2.2) + '</span><div><div style="font:600 22px/1.2 ' + VR.DISP + '">' + esc(mem ? (mem.decided_by === "auto" ? t.valideAuto : t.valide) : t.enregistree) +
        '</div><div style="font-size:14px;color:var(--ink2)">' + esc(mem ? t.codeCompare(mem.code, mem.restart ? hm(mem.restart, lg, true) : "") : t.codeInconnu) + "</div></div></div>" +
        VR.kv(t.hub, li ? hubHote(li.url) : "—") + VR.kv(t.baseL, q ? baseDe(d, s, q) : "—") + VR.kv(t.cle, li && li.token ? t.cleGardee : t.cleAucune) +
        VR.kv(t.empreinte, li && li.ca_sha256 ? li.ca_sha256.slice(0, 11) + "…" + li.ca_sha256.slice(-11) : t.aucuneAc) +
        '<div style="display:flex;gap:10px;flex-wrap:wrap;margin-top:18px">' + VR.btn(t.refaire, "retry", "sec", ' data-ra="refaire"') + VR.btn(t.autreHub, "hub", "sec", ' data-ra="autre"') + "</div>") +
        VR.card("c5", VR.panelHead("user", t.peut, t.peutMeta) + (li ? VR.kv(t.d1, li.telemetry ? t.oui : t.non) + VR.kv(t.d2, li.reports ? t.oui : t.non) + VR.kv(t.d3, li.metadata ? t.oui : t.non) +
          VR.kv(t.d4, li.update ? t.oui : t.non) + VR.kv(t.d5, li.receiver_updates ? t.oui : t.non) : "") + VR.p(t.peutNote, "margin:12px 0 0;font-size:13px;color:var(--mut);line-height:1.5"));
    } else {
      chip = VR.chipc("mut", t.cDebut(s.n));
      var hint = d.page.set.pairing_hint || {}, last = hubHote(hint.last || (hint.known || [])[0] || ""), hp = last.split(":");
      var etatEnvoi = envoi ? t.envoi : d.page.rgErreur ? t.inconnu : d.status && d.status.logged_in ? t.aucune : t.connexion;
      html = VR.card("c7", VR.panelHead("hub", t.relier) +
        '<p role="status" style="margin:0 0 16px;font-weight:600">' + esc(etatEnvoi) + '</p><div class="fg fg2">' +
        VR.fd({ label: t.recepteurL, ctl: "select", value: q ? q.id : "", k: "ap:rx", options: s.rx.map(function (x, i) { return [x.id, (i + 1) + " · " + VR.libelle(d, x.id)]; }) }) +
        VR.fd({ label: t.nomBase, value: q ? (preview(s, q.id).mountpoints || [])[0] || "" : "", ro: true, hint: t.nomBaseHint }) +
        VR.fd({ label: t.adresse, value: VR.val("ap:host", hp[0] || ""), k: "ap:host", hint: t.adresseHint }) +
        VR.fd({ label: t.port, value: VR.val("ap:port", hp[1] || "8443"), k: "ap:port", attrs: ' inputmode="numeric"' }) + "</div>" +
        VR.swRow(t.position, t.envoiPosTxt, "") +
        '<div style="display:flex;gap:10px;flex-wrap:wrap;margin-top:18px">' + VR.btn(t.relierB, "arrow", envoi ? "off" : "pri", ' data-ra="relier"') + "</div>") +
        VR.card("c5", VR.panelHead("eye", t.comment) + etapes(t, lg, [{ s: envoi ? "attente" : "", t: t.envoyer }, { s: "", t: t.e2 }, { s: "", t: t.e3 }, { s: "", t: t.e4 }]) +
          VR.p(t.commentTxt, "margin:12px 0 0;font-size:13px;color:var(--mut);line-height:1.5"));
    }
    // La zone commune peut être dans un volet replié. Garder la tentative
    // et la réponse visibles en tête de page jusqu'à la demande suivante.
    var echec = echecDemande ? '<p class="p" role="alert">' +
      esc((lg === "fr" ? "Demande non transmise à " : "Request not sent to ") + echecDemande.adresse + ". " +
        VR.erreurTexte(lg, echecDemande.erreur)) + "</p>" : "";
    var page = VR.ph(t.h1, t.sous, chip) + echec + '<div class="g">' + html + tableau(t, lg, d, s) + "</div>";
    return VR.inks(page) + "\n<!-- vigie:ajouts -->\n" + ajouts(t, lg, d, s);
  }

  function ajouts(t, lg, d, s) {
    var h = '<div class="g">' + VR.card("c12", VR.panelHead("sliders", t.plus) + VR.zoneMessage() + (d.status && !d.status.logged_in ? VR.p(t.connexion, "margin:8px 0 0;font-size:13px;color:var(--mut)") : "") +
      '<div style="display:flex;gap:10px;flex-wrap:wrap;margin-top:12px">' + VR.btn(t.chercher, "eye", "sec", ' data-ra="chercher"') + "</div>" +
      (trouves ? VR.p(t.trouve(trouves), "margin:12px 0 0;font-size:14px;color:var(--ink2)") : ""));
    if (s.vue === "debut") {
      var autres = s.rx.filter(function (q) { return !q.hub_link && (!s.cible || q.id !== s.cible.id); });
      if (autres.length) {
        h += VR.card("c12", VR.panelHead("chip", t.avec) + autres.map(function (q) {
          return '<label style="display:flex;align-items:center;gap:10px;min-height:44px;font-size:14px"><input type="checkbox" data-avec="' + esc(q.id) + '"> ' + esc(VR.libelle(d, q.id)) + "</label>";
        }).join(""));
      }
    }
    s.rx.filter(function (q) { return q.hub_link; }).forEach(function (q) {
      var hl = q.hub_link;
      h += VR.formulaire({ titre: t.options(VR.libelle(d, q.id)), icone: "hub", attrs: ' data-form="liaison" data-pipeline="' + esc(q.id) + '" data-url="' + esc(hl.url) + '"',
        html: VR.swRow(t.tele, "", VR.sw(!!hl.telemetry, t.tele, ' data-f="telemetry"')) + VR.swRow(t.majRx, "", VR.sw(!!hl.receiver_updates, t.majRx, ' data-f="receiver_updates"')),
        boutons: VR.btn(t.optEnr, "check", "sec", ' data-ra="liaison"') + VR.btn(t.retirer, "x", "sec", ' data-ra="retirerLiaison"') });
    });
    if (s.hubs.length) {
      var maj = s.hubs.some(function (x) { return x.update; });
      h += VR.card("c12", VR.panelHead("down", t.majSt) + VR.swRow(t.majSt, t.majStTxt, VR.sw(maj, t.majSt, ' data-ra="majSt" data-on="' + (maj ? "1" : "") + '"')));
    }
    return h + "</div>";
  }

  // Interrogation de la demande en cours (3 s) ; les états finaux sont gardés pour la page.
  var dit = null; // dernier état annoncé par brancher() (une seule annonce par état)
  function interroger(o, lg) {
    clearTimeout(suivi);
    suivi = setTimeout(function () { o.rafraichir(); }, 3000);
  }

  function brancher(main, d, o) {
    var lg = o.langue(), t = T[lg], s = etat(d);
    redessiner = o.rendre;
    if (!s.cible) { return; }
    if (viserRemplacement) {
      viserRemplacement = false;
      var hote = main.querySelector('[data-k="ap:host"]');
      if (hote) { hote.focus({ preventScroll: true }); hote.scrollIntoView({ block: "center" }); }
    }
    var on = function (act, fn) { main.querySelectorAll('[data-ra="' + act + '"]').forEach(function (b) { b.addEventListener("click", function () { fn(b); }); }); };
    VR.brancherChamps(main, o);
    if (s.vue === "pending") { interroger(o, lg); }
    var poll = d.page.poll;
    if (poll && (poll.state === "refused" || poll.state === "expired")) {
      var m = souvenir();
      if (!m || m.etat !== "refused" || m.code !== poll.code) { memo({ etat: "refused", code: poll.code, refus: Date.now(), url: m && m.url, pipelines: s.flow && s.flow.pipelines }); }
    }
    // annoncer redessine la page, donc rappelle brancher ; une annonce faite à chaque dessin bouclait sans
    // fin (« Maximum call stack size exceeded », vu par l'essai Chromium quand la Station répond encore
    // « done »). Chaque état n'est annoncé qu'une fois. Finitions : « Liaison enregistrée » n'est annoncée
    // que pour la demande suivie par cette page (souvenir « pending », même code) ; une ancienne liaison que
    // la Station dit encore « done » (autre onglet, page rouverte) n'est ni annoncée ni gardée comme
    // nouvelle.
    if (poll && poll.state === "done") {
      var m2 = souvenir() || {}, code = s.flow && s.flow.code;
      var net = function (c) { return String(c || "").replace(/[^0-9A-Za-z]/g, "").toUpperCase(); };
      var suivie = m2.etat === "pending" && (!m2.code || !code || net(m2.code) === net(code));
      if (suivie) {
        memo({ etat: "done", code: m2.code || code, at: Date.now(), restart: Date.now() + 2000, decided_by: poll.decision && poll.decision.decided_by, pipelines: m2.pipelines, url: m2.url });
        setTimeout(function () { o.rafraichir(); }, 2500);
        VR.annoncer(o, t.sauve, "ok");
      }
    }
    if (poll && poll.state === "confirmation_pending" && dit !== "confirmation") { dit = "confirmation"; VR.annoncer(o, t.confirmation, ""); }
    if (!poll || poll.state !== "confirmation_pending") { dit = null; }
    var remplacement = function (url, ids) {
      var lies = ids.filter(function (id) {
        return liaison(s, id) || s.rx.some(function (q) { return q.id === id && q.hub_link; });
      });
      if (!lies.length) { return false; }
      return window.confirm(t.remplacer(lies.join(", "), url)) ? true : null;
    };
    var demarrer = function (url, ids, remplacer) {
      if (envoi) { return; }
      envoi = true;
      echecDemande = null;
      VR.ecrire(o, lg, "/api/pairing/start", { url: url, pipeline: ids[0], pipelines: ids, replace: !!remplacer }).then(function (r) {
        memo({ etat: "pending", url: url, pipelines: ids, code: r.code });
        versDebut = false;
        return o.rafraichir().then(function () { envoi = false; VR.annoncer(o, "", ""); });
      }, function (e) {
        envoi = false;
        echecDemande = { adresse: hubHote(url).replace(/^.*@/, ""), erreur: e };
        o.rendre();
        var message = main.querySelector("p[role=alert]");
        if (message) { message.scrollIntoView({ block: "center" }); }
      });
    };
    on("relier", function (b) {
      var sec = b.closest("section"), host = (VR.val("ap:host", "") || (sec.querySelector('[data-k="ap:host"]') || {}).value || "").trim();
      var port = (VR.val("ap:port", "") || (sec.querySelector('[data-k="ap:port"]') || {}).value || "8443").trim();
      var ids = [s.cible.id];
      main.querySelectorAll("[data-avec]").forEach(function (c) { if (c.checked) { ids.push(c.getAttribute("data-avec")); } });
      var url = host ? "https://" + host + (port ? ":" + port : "") : "";
      if (envoi) { return; }
      if (!url) { VR.annoncer(o, lg === "fr" ? "Indiquez l’adresse du hub." : "Enter the hub address.", "err"); return; }
      var accord = remplacement(url, ids);
      if (accord !== null) { demarrer(url, ids, accord); }
    });
    on("annuler", function () {
      VR.ecrire(o, lg, "/api/pairing/cancel", {}).then(function () { memo(null); o.rafraichir(); }, function () { o.rafraichir(); });
    });
    on("relancer", function () {
      var m = souvenir() || {}, host = (VR.val("ap:url", "") || "").trim(), url = host ? "https://" + host : m.url || "";
      var ids = (s.flow && s.flow.pipelines) || [s.cible.id];
      if (envoi) { return; }
      if (!url) { VR.annoncer(o, lg === "fr" ? "Indiquez l’adresse du hub." : "Enter the hub address.", "err"); return; }
      var accord = remplacement(url, ids);
      if (accord === null) { return; }
      o.api("/api/pairing/cancel", { methode: "POST", corps: {} }).catch(function () { return null; }).then(function () { demarrer(url, ids, accord); });
    });
    on("refaire", function () { var li = liaison(s, s.cible.id); demarrer(li ? "https://" + hubHote(li.url) : "", [s.cible.id], true); });
    on("autre", function () { memo(null); VR.brouillon["ap:rx"] = s.cible.id; VR.brouillon["ap:host"] = ""; versDebut = true; o.rendre(); });
    main.querySelectorAll("[data-lien]").forEach(function (a) {
      a.addEventListener("click", function (ev) {
        ev.preventDefault();
        var v = a.getAttribute("data-lien"), p = v.split(":");
        if (v === "annuler") { main.querySelector('[data-ra="annuler"]').click(); return; }
        if (v === "relancer") { main.querySelector('[data-ra="relancer"]').click(); return; }
        if (p[0] === "refaire") { var li = liaison(s, p[1]); demarrer(li ? "https://" + hubHote(li.url) : "", [p[1]], true); return; }
        if (p[0] === "choisir") { VR.brouillon["ap:rx"] = p[1]; o.rendre(); }
      });
    });
    on("chercher", function () {
      o.api("/api/pairing/discover").then(function (r) {
        trouves = (r.found || []).map(function (x) { return typeof x === "string" ? x : x.url || x.address || JSON.stringify(x); });
        if (trouves.length) { VR.brouillon["ap:host"] = hubHote(trouves[0]).split(":")[0]; VR.brouillon["ap:port"] = hubHote(trouves[0]).split(":")[1] || "8443"; }
        o.rendre();
      }, function (e) { VR.annoncer(o, VR.erreurTexte(lg, e), "err"); });
    });
    main.querySelectorAll('[data-form="liaison"] [role="switch"]').forEach(function (sw) {
      VR.brancherSwitch(sw, function () { sw.setAttribute("aria-checked", sw.getAttribute("aria-checked") === "true" ? "false" : "true"); });
    });
    on("liaison", function (b) {
      var sec = b.closest("section"), f = VR.lire(sec);
      VR.appliquer(o, lg, [{ op: "hub_set", pipeline: sec.getAttribute("data-pipeline"), url: sec.getAttribute("data-url"), telemetry: !!f.telemetry, receiver_updates: !!f.receiver_updates }]).catch(function () { /* affiché */ });
    });
    on("retirerLiaison", function (b) {
      if (b.getAttribute("data-confirme") !== "1") { b.setAttribute("data-confirme", "1"); b.lastChild.nodeValue = t.confirmer(t.retirer); return; }
      memo(null);
      VR.appliquer(o, lg, [{ op: "hub_remove", pipeline: b.closest("section").getAttribute("data-pipeline") }]).catch(function () { /* affiché */ });
    });
    main.querySelectorAll('[data-ra="majSt"]').forEach(function (sw) {
      VR.brancherSwitch(sw, function () { VR.appliquer(o, lg, [{ op: "hub_station_updates", enabled: sw.getAttribute("data-on") !== "1" }]).catch(function () { /* affiché */ }); });
    });
  }

  Vigie.page({
    onglet: "reglages.html", sous: "reglages-appairage.html", titre: { fr: "Réglages", en: "Settings" }, intervalle: 0,
    charger: function (api) {
      var lire = function (c) { return api(c).catch(function (x) { if (x instanceof Vigie.Muet) { throw x; } return { erreur: x.message || x.code || String(x.statut || "?") }; }); };
      return Promise.all([api("/api/settings"), lire("/api/vigie/reglages")]).then(function (r) {
        var pg = { set: r[0], rg: r[1] && !r[1].erreur ? r[1] : null, rgErreur: r[1] && r[1].erreur ? r[1].erreur : null, poll: null };
        if (!(r[1] && r[1].pairing && r[1].pairing.flow)) { return pg; }
        return api("/api/pairing/poll", { methode: "POST", corps: {} }).then(function (p) { pg.poll = p; return pg; },
          function (x) { if (x instanceof Vigie.Muet) { throw x; } pg.poll = { state: "pending", erreur: x.message }; return pg; });
      });
    },
    contenu: contenu, brancher: brancher
  });
})();

// SPDX-License-Identifier: AGPL-3.0-or-later
// La Station conserve la demande, vérifie le hub et continue le suivi sans la page.
// Le navigateur ne contacte que la Station. Les réponses au suivi décrivent l’état
// courant, jamais un délai de validité déduit par la page.
/* global VigieVue, Vigie, VR */
(function () {
  "use strict";
  var esc = VR.esc;
  var suivi, rafraichir, redessiner;
  var versDebut = false, viserRemplacement = location.hash === "#remplacement";
  var envoi = false, echecDemande = null, confiance = null;
  var CLE = "vigie.appairage";
  window.addEventListener("hashchange", function () {
    viserRemplacement = location.hash === "#remplacement";
    if (viserRemplacement && redessiner) redessiner();
  });
  document.addEventListener("visibilitychange", function () {
    clearTimeout(suivi);
    if (!document.hidden && rafraichir && !envoi) rafraichir();
  });
  var T = {
    fr: {
      acces: "Accès refusé par le hub", reprendre: "Relier de nouveau",
      arretSuppression: "Abandonner arrête la reprise automatique de cette demande.",
      arret: "Abandonner arrête la reprise automatique. Pour reprendre, choisissez « Relier de nouveau ».",
      confirmerArret: "Arrêter la reprise automatique ? Vous devrez choisir « Relier de nouveau » pour la reprendre.",
      motifs: {
        clock: "En attente de la synchronisation de l’heure de la Station. Sans serveur de temps sur votre réseau, la Station essaie quand même après cinq minutes si sa date paraît juste.",
        receiver_absent: "Récepteur débranché, la demande reprendra à son retour.",
        serial_wait: "La Station attend le numéro de série du récepteur.",
        serial_changed: "Le numéro de série du récepteur a changé. Vérifiez le récepteur avant de le relier.",
        receiver_missing: "Ce récepteur ne figure plus dans les réglages de la Station.",
        settings_changed: "Les réglages ont changé. La Station reprend la demande avec les réglages actuels.",
        output_conflict: "Une autre sortie de la Station utilise déjà cette adresse du hub. Retirez-la dans les réglages, puis recommencez.",
        settings_conflict: "Les réglages ont changé après l’accord du hub. Vérifiez-les avant de recommencer.",
        opening: "Connexion au hub…", retry: "Hub injoignable. La Station réessaiera automatiquement.",
        unreachable: "Hub injoignable. La Station réessaiera automatiquement. Vérifiez aussi l’adresse et le port HTTPS des Stations.",
        busy: "Le hub est occupé. La Station réessaiera automatiquement.",
        rate_limit: "Le hub demande de patienter avant le prochain essai.",
        interrupted: "Échange interrompu. La Station va réessayer.",
        expired: "Demande expirée.", identity: "Vérifiez l’identité du hub auprès de l’exploitant.",
        signature: "Signature refusée. Vérifiez l’heure et la clé de la Station.",
        https: "Vérifiez l’adresse et le port HTTPS des Stations avec l’exploitant.",
        bad_reply: "La Station ne peut pas lire la réponse du hub.",
        writing: "La Station termine un autre enregistrement.",
        settings_unreadable: "Réglages momentanément illisibles. La Station va réessayer.",
        storage: "La Station ne peut pas enregistrer la liaison. Vérifiez l’espace disponible et les droits d’écriture.",
        key_missing: "La clé de la Station est absente. La demande n’a pas pu reprendre. Les liaisons existantes sont conservées.",
        key_invalid: "La clé de la Station est absente ou illisible. La demande n’a pas pu reprendre. Les liaisons existantes sont conservées.",
        renewal_delay: "La Station attend avant de renouveler la demande. Elle peut faire une demande par heure.",
        reopening: "La Station renouvelle la demande.",
        confirmation_failed: "Confirmation refusée par le hub. Vérifiez la liaison avec son administrateur.",
        refused: "Demande refusée par l’administrateur du hub.", cancelled: "Demande annulée.",
        not_withdrawn: "Demande oubliée par la Station, mais le hub n’a pas confirmé son retrait. La Station réessaiera, sauf si l’identité du hub reste à vérifier. L’administrateur du hub peut aussi la refuser, sinon elle expirera dans sept jours au plus.",
        accepted_first: "Le hub avait déjà accepté la demande. La liaison se termine. Vous pourrez ensuite la retirer dans les réglages.",
        already_accepted: "Demande oubliée par la Station. Le hub l’avait déjà acceptée. Demandez à son administrateur de vérifier la liaison."
      },
      h1: "Appairage avec le hub", sous: "La Station envoie la demande. L’administrateur du hub clique sur « Accepter ».",
      cAttente: "En attente de l'administrateur", cDebut: function (n) { return "Récepteur " + n + " pas encore relié"; },
      cExpire: "Demande expirée", cRelies: function (n) { return n > 1 ? n + " récepteurs reliés" : "1 récepteur relié"; },
      rx: function (n, l) { return "Récepteur " + n + (l ? " · " + l : ""); },
      enCours: "Demande en cours", recu: "Demande reçue, en attente. Vous pouvez fermer cette page.",
      verifie: "Identité du hub vérifiée.", premiere: "Identité du hub non vérifiée : c'est une première connexion. Elle est maintenant mémorisée.",
      attenteService: "La Station attend de pouvoir transmettre la demande. Vous pouvez fermer cette page.",
      trop: "Trop de demandes en attente sur le hub. Attendez quelques minutes ou demandez à l’opérateur de les refuser.",
      erreur: "Liaison interrompue", verifier: "Vérifiez la liaison avec l’administrateur du hub.",
      autorite: "L’autorité du hub a changé. Vérifiez la nouvelle identité auprès de l’exploitant avant de continuer.",
      retablir: "Réinitialiser la confiance et relier",
      accord: function (url) { return "Avez-vous vérifié la nouvelle identité de " + url + " auprès de l’exploitant ? Confirmez pour oublier l’ancienne autorité et relancer la demande."; },
      nomPris: function (a, b) { return "Le nom " + a + " était pris : votre base s'appelle " + b + "."; },
      codeAria: function (c) { return "Code à comparer : " + c.replace(/-/g, "").split("").join(" "); },
      ancien: "Ce hub utilise l’ancienne procédure. Communiquez ce code à son administrateur avant qu’il accepte.",
      annuler: "Annuler la demande", ou: "Où en est la demande", etapes: "Étapes de l'appairage",
      e1: "Demande envoyée", e3: "Accord du hub", e4: "Enregistrement de la liaison",
      fait: "fait :", enCoursE: "en cours :", aVenir: "à venir :", refuseE: "refusé :",
      remplacer: function (ids, url) { return "Remplacer la liaison de " + ids + " par celle de " + url + " ?"; },
      voit: "Ce que voit le hub", station: "Station", base: "Base proposée", recepteur: "Récepteur", position: "Position approchée",
      logiciel: "Logiciel", sansPos: "non envoyée", voitNote: "Une position déclarée est arrondie au centième de degré, soit environ 1 km.",
      relier: "Relier la Station", adresse: "Adresse du hub", adresseHint: "Nom ou adresse IP, suivi du port si nécessaire. Par exemple hub.exemple.fr:8443.",
      saisie: "Indiquez l’adresse du hub.", incorrecte: "Vérifiez l’adresse du hub. Indiquez un nom ou une adresse IP, avec le port si nécessaire.",
      aucune: "Aucune demande envoyée", envoi: "Envoi de la demande…", envoyer: "Envoyer la demande", relierB: "Relier", comment: "Comment ça se passe",
      parAdmin: "Refusée par l'administrateur du hub", motif: function (m) { return "Motif : « " + m + " »"; }, sansMotif: "Aucun motif donné par le hub.",
      expTxt: "Le hub n’a pas reçu de réponse à temps.", annulee: "Demande annulée", restee: "Demande abandonnée",
      relancer: "Relancer la demande", abandonner: "Abandonner",
      relie: function (r) { return r + " relié au hub"; }, confirmation: "Liaison enregistrée. La Station attend la confirmation du hub.",
      codeCompare: function (c) { return "Code de l’ancien hub : " + c + "."; },
      hub: "Hub", baseL: "Base", cle: "Clé d'accès de la station", cleGardee: "•••••••• (gardée sur la station)", cleAucune: "aucune", empreinte: "Empreinte du certificat du hub", aucuneAc: "aucune autorité enregistrée",
      refaire: "Refaire l’appairage", autreHub: "Relier à un autre hub",
      peut: "Ce que le hub peut faire", peutMeta: "accordé à l'appairage", d1: "Lire l'état de la station (télémétrie)", d2: "Recevoir les rapports d'erreur", d3: "Recevoir l'antenne et la position déclarées",
      d4: "Planifier les mises à jour de la station", d5: "Mettre à jour le récepteur", oui: "oui", non: "non", peutNote: "La mise à jour du récepteur n'est jamais accordée d'office.",
      table: "Récepteurs et hub", th: ["N°", "Récepteur", "Base", "Liaison au hub", "Depuis", ""], reliee: "Reliée", attente: "En attente", refuseeT: "Refusée", pasReliee: "Pas encore reliée",
      inconnu: "inconnu", ajd: function (h) { return "aujourd'hui " + h; }, libre: function (n, m) { return m - n > 0 ? (m - n > 1 ? (m - n) + " emplacements libres" : "Un emplacement libre") + " : " + n + (n > 1 ? " récepteurs branchés sur " : " récepteur branché sur ") + m + "." : "Aucun emplacement libre : " + n + " récepteurs sur " + m + "."; },
      options: function (r) { return "Liaison de " + r; }, tele: "Envoyer la télémétrie (état, diagnostics)", majRx: "Mises à jour du récepteur sur ordre du hub", optEnr: "Enregistrer la liaison", retirer: "Retirer la liaison",
      majSt: "Mises à jour de la station planifiées par le hub", majStTxt: "La station lit le plan du hub, vérifie la signature et bascule dans sa fenêtre ; jamais sans plan.",
      avec: "Relier aussi dans la même demande", confirmer: function (x) { return "Confirmer : " + x + " ?"; }, connexion: "Connectez-vous pour voir et suivre une demande en cours."
    },
    en: {
      acces: "Access denied by the hub", reprendre: "Link again",
      arretSuppression: "Cancelling stops automatic retries for this request.",
      arret: "Cancelling stops automatic retries. To resume, choose “Link again”.",
      confirmerArret: "Stop automatic retries? You will need to choose “Link again” to resume.",
      motifs: {
        clock: "Waiting for the Station clock to synchronise. If your network has no time server, the Station tries anyway after five minutes when its date looks right.",
        receiver_absent: "Receiver disconnected. The request will resume when it reconnects.",
        serial_wait: "Waiting for the receiver’s serial number.",
        serial_changed: "The receiver’s serial number has changed. Check the receiver before linking it.",
        receiver_missing: "This receiver is no longer in the Station settings.",
        settings_changed: "Settings have changed. The Station is resuming the request with the current settings.",
        output_conflict: "Another Station output already uses this hub address. Remove it in Settings, then try again.",
        settings_conflict: "The settings changed after the hub gave its approval. Check them before trying again.",
        opening: "Connecting to the hub…", retry: "Hub unreachable. The Station will retry automatically.",
        unreachable: "Hub unreachable. The Station will retry automatically. Also check the address and the HTTPS port for Stations.",
        busy: "The hub is busy. The Station will retry automatically.",
        rate_limit: "The hub has asked the Station to wait before trying again.",
        interrupted: "Connection interrupted. The Station will retry.",
        expired: "Request expired.", identity: "Check the identity of the hub with the operator.",
        signature: "Signature rejected. Check the Station clock and key.",
        https: "Check the hub address and HTTPS port for Stations with the operator.",
        bad_reply: "The Station cannot read the response from the hub.",
        writing: "The Station is finishing another save.",
        settings_unreadable: "The Station cannot read its settings right now. It will retry.",
        storage: "The Station cannot save the link. Check available space and write permissions.",
        key_missing: "The Station key is missing. The request could not resume. Existing links have been kept.",
        key_invalid: "The Station key is missing or unreadable. The request could not resume. Existing links have been kept.",
        renewal_delay: "The Station is waiting to renew the request. It can send one request per hour.",
        reopening: "The Station is renewing the request.",
        confirmation_failed: "The hub rejected the confirmation. Check the link with its administrator.",
        refused: "The hub administrator refused the request.", cancelled: "Request cancelled.",
        not_withdrawn: "The Station has dropped the request, but the hub has not confirmed its withdrawal. The Station will retry unless the identity of the hub still needs checking. The hub administrator can also refuse it. Otherwise it will expire within seven days.",
        accepted_first: "The hub had already accepted the request. The link is being completed. You can then remove it in Settings.",
        already_accepted: "The Station has dropped the request. The hub had already accepted it. Ask the hub administrator to check the link."
      },
      h1: "Pairing with the hub", sous: "The station sends a request. The hub administrator clicks “Accept”.",
      cAttente: "Waiting for the administrator", cDebut: function (n) { return "Receiver " + n + " not linked yet"; },
      cExpire: "Request expired", cRelies: function (n) { return n > 1 ? n + " receivers linked" : "1 receiver linked"; },
      rx: function (n, l) { return "Receiver " + n + (l ? " · " + l : ""); },
      enCours: "Request in progress", recu: "Request received, awaiting approval. You can close this page.",
      verifie: "Hub identity verified.", premiere: "Hub identity not verified. This is the first connection. The station has now saved the identity.",
      attenteService: "The station is waiting to send the request. You can close this page.",
      trop: "Too many pending requests on the hub. Wait a few minutes or ask the operator to refuse them.",
      erreur: "Link interrupted", verifier: "Check the link with the hub administrator.",
      autorite: "The hub’s certificate authority has changed. Check its new identity with the operator before continuing.",
      retablir: "Reset trust and link",
      accord: function (url) { return "Have you checked the new identity of " + url + " with the operator? Confirm to forget the old authority and send a new request."; },
      nomPris: function (a, b) { return "The name " + a + " was taken. Your base is called " + b + "."; },
      codeAria: function (c) { return "Code to compare: " + c.replace(/-/g, "").split("").join(" "); },
      ancien: "This hub uses the previous procedure. Give this code to its administrator before they accept.",
      annuler: "Cancel the request", ou: "Request progress", etapes: "Pairing steps",
      e1: "Request sent", e3: "Hub approval", e4: "Save the link",
      fait: "done:", enCoursE: "in progress:", aVenir: "to come:", refuseE: "refused:",
      remplacer: function (ids, url) { return "Replace the link for " + ids + " with " + url + "?"; },
      voit: "What the hub sees", station: "Station", base: "Proposed base", recepteur: "Receiver", position: "Approximate position",
      logiciel: "Software", sansPos: "not sent", voitNote: "A declared position is rounded to a hundredth of a degree, about 1 km.",
      relier: "Link the station", adresse: "Hub address", adresseHint: "Name or IP address, followed by the port if needed. For example hub.example.org:8443.",
      saisie: "Enter the hub address.", incorrecte: "Check the hub address. Enter a name or an IP address with the port if needed.",
      aucune: "No request sent", envoi: "Sending request…", envoyer: "Send the request", relierB: "Link", comment: "How it works",
      parAdmin: "Refused by the hub administrator", motif: function (m) { return "Reason: “" + m + "”"; }, sansMotif: "No reason given by the hub.",
      expTxt: "The hub did not receive an answer in time.", annulee: "Request cancelled", restee: "Dropped request",
      relancer: "Send the request again", abandonner: "Give up",
      relie: function (r) { return r + " linked to the hub"; }, confirmation: "Link saved. The station is waiting for confirmation from the hub.",
      codeCompare: function (c) { return "Older hub code: " + c + "."; },
      hub: "Hub", baseL: "Base", cle: "Station access key", cleGardee: "•••••••• (kept on the station)", cleAucune: "none", empreinte: "Hub certificate fingerprint", aucuneAc: "no authority saved",
      refaire: "Pair again", autreHub: "Link to another hub",
      peut: "What the hub may do", peutMeta: "granted at pairing", d1: "Read the station state (telemetry)", d2: "Receive error reports", d3: "Receive the declared antenna and position",
      d4: "Schedule station updates", d5: "Update the receiver", oui: "yes", non: "no", peutNote: "Receiver updates are never granted by default.",
      table: "Receivers and hub", th: ["No.", "Receiver", "Base", "Hub link", "Since", ""], reliee: "Linked", attente: "Pending", refuseeT: "Refused", pasReliee: "Not linked yet",
      inconnu: "unknown", ajd: function (h) { return "today " + h; }, libre: function (n, m) { return m - n > 0 ? (m - n > 1 ? (m - n) + " free slots" : "One free slot") + ": " + n + (n > 1 ? " receivers connected out of " : " receiver connected out of ") + m + "." : "No free slot: " + n + " receivers out of " + m + "."; },
      options: function (r) { return "Link of " + r; }, tele: "Send telemetry (state, diagnostics)", majRx: "Receiver updates ordered by the hub", optEnr: "Save the link", retirer: "Remove the link",
      majSt: "Station updates scheduled by the hub", majStTxt: "The station reads the hub's plan, checks the signature and switches within its window; never without a plan.",
      avec: "Also link in the same request", confirmer: function (x) { return "Confirm: " + x + "?"; }, connexion: "Sign in to see and follow a request in progress."
    }
  };

  // Seulement pour rappeler, à l'onglet qui a suivi l'ancien hub, le code
  // déjà affiché avant la relance. L’attente ne dépend pas de ce souvenir.
  function memo(v) {
    try {
      if (v) sessionStorage.setItem(CLE, JSON.stringify(v));
      else sessionStorage.removeItem(CLE);
    } catch (_) { /* stockage refusé */ }
  }
  function souvenir() {
    try { return JSON.parse(sessionStorage.getItem(CLE) || "null"); }
    catch (_) { return null; }
  }
  function jour(ms, lg) {
    var x = new Date(ms), langue = lg === "fr" ? "fr-FR" : "en-GB";
    if (x.toDateString() === new Date().toDateString()) return T[lg].ajd(x.toLocaleTimeString(langue, { hour: "2-digit", minute: "2-digit" }));
    return x.toLocaleDateString(langue, { day: "numeric", month: "short", year: "numeric" });
  }
  // Ne pas substituer l’adresse ni perdre un port HTTPS explicite (y compris 443).
  // La Station assure la validation finale du nom et du certificat.
  function adresse(valeur, memorisee) {
    var m = /^(?:https:\/\/)?([a-z0-9._-]+|\[[0-9a-f:.]+\])(?::([0-9]{1,5}))?\/?$/i.exec(String(valeur || "").trim());
    if (!m) return "";
    // Une ancienne URL HTTPS enregistrée sans port désigne le port standard.
    var port = m[2] ? Number(m[2]) : memorisee ? 443 : 8443;
    return port > 0 && port <= 65535 ? "https://" + m[1] + ":" + port : "";
  }
  function hubHote(u) { return String(u || "").replace(/^https?:\/\//i, "").replace(/\/$/, ""); }
  function hoteMemorise(url) { return hubHote(adresse(url, true) || url); }
  function motifService(t, f, defaut) {
    var cle = f.message_code;
    if (cle === "confirming") return t.confirmation;
    if (Object.prototype.hasOwnProperty.call(t.motifs, cle)) return t.motifs[cle];
    // Les versions antérieures et les erreurs locales peuvent encore fournir
    // un texte en français seulement. Ne pas le recopier dans la page anglaise.
    return t === T.fr && f.message || defaut;
  }
  // Une demande oubliée ici peut rester sur le hub. Le dire après l’abandon.
  function resteAuHub(t, r) {
    var cle = r && r.message_code;
    return ["not_withdrawn", "already_accepted", "accepted_first"].includes(cle) ? t.motifs[cle] : "";
  }
  // Rappel gardé après un rechargement, jusqu’à la réponse du hub. Ne pas répéter le message du clic.
  function restees(t, s) {
    var zone = VR.zoneMessage();
    return s.restees.map(function (r) {
      var texte = resteAuHub(t, r);
      return texte && !zone.includes(esc(texte)) ? '<div class="g" data-demande-restee>' +
        VR.card("c12", VR.panelHead("hub", t.restee) + VR.p(texte, "margin:0 0 14px;line-height:1.55") + VR.kv(t.hub, hubHote(r.url))) + "</div>" : "";
    }).join("");
  }
  function erreurLocale(lg, e) {
    var t = T[lg];
    if (e.statut === 429) return t.trop;
    if (lg === "fr" || !e.statut || e.statut === 401) return VR.erreurTexte(lg, e);
    var messages = {
      hub_address_missing: t.saisie, hub_address_invalid: t.incorrecte,
      pipeline_invalid: "Check that the selected receiver is connected.",
      config_invalid: "Check the receivers and the Station settings.",
      pairing_key: "Check the Station key and the identity of the hub.",
      pairing_busy: "Another request is in progress. Try again shortly.",
      pairing_exists: "Cancel the current request before sending a new one.",
      replace_confirmation_required: "Confirm the replacement of the existing link.",
      already_saved: t.confirmation, unavailable: "The pairing service is unavailable."
    };
    return Object.prototype.hasOwnProperty.call(messages, e.code) ? messages[e.code] :
      motifService(t, { message_code: (e.corps || {}).message_code || e.code }, t.verifier);
  }
  function actif(etape) { return ["pending", "waiting", "confirming", "confirmation_pending", "accepted"].includes(etape); }
  function disponible(d, q) {
    var p = ((d.status && d.status.pipelines) || []).find(function (x) { return x.id === q.id; });
    var entrees = p && p.inputs;
    return q.enabled !== false && !(p && p.suspended) && (!entrees || !entrees.length ||
      entrees.some(function (e) { return e.state !== "absent" && e.state !== "disabled"; }));
  }
  function hubsDe(statut) {
    return Array.isArray(statut.hubs) && statut.hubs.length ? statut.hubs : statut.hub ? [statut.hub] : [];
  }
  function aRevoir(hubs) {
    return hubs.filter(function (h) { return h.state === "starting" || h.state === "refused"; })
      .map(function (h) { return h.pipeline + ":" + h.state; }).sort().join(",");
  }
  function etat(d) {
    var rx = VR.recepteurs(d.page.set), pr = (d.page.rg || {}).pairing || {};
    var flow = pr.flow && Object.assign({}, pr.flow, d.page.poll);
    if (flow && !flow.state) flow.state = "pending";
    var s = { rx: rx, flow: flow, hubs: pr.hubs || [], previews: pr.previews || [], restees: pr.withdrawals || [] };
    // Le service a arrêté la demande. Ne jamais reprendre sa cible sur
    // le premier récepteur restant, même si la liste a changé entre deux lectures.
    if (flow && flow.message_code === "receiver_missing") {
      s.vue = "supprime";
      return s;
    }
    var lies = rx.filter(function (q) { return q.hub_link; });
    var statut = d.page.statut || d.status || {};
    var hubs = hubsDe(statut);
    s.aRevoir = aRevoir(hubs);
    // Plusieurs récepteurs peuvent joindre la même adresse avec des droits différents.
    s.refus = lies.filter(function (q) {
      return hubs.some(function (h) {
        return h.state === "refused" && (h.pipeline === q.id || (!h.pipeline && hubs.length === 1 && lies.length === 1));
      });
    });
    var libres = rx.filter(function (q) { return !q.hub_link && disponible(d, q); });
    if (flow && flow.state !== "done") s.vue = flow.state;
    else if (!versDebut && (lies.length || flow)) s.vue = "relie";
    else s.vue = "debut";
    if (s.vue === "debut") {
      var choix = VR.brouillon["ap:rx"];
      s.cible = rx.find(function (q) { return q.id === choix; }) || libres[0];
    } else if (flow && flow.pipelines) {
      s.cible = rx.find(function (q) { return q.id === flow.pipelines[0]; });
    }
    if (s.vue === "relie" && s.refus.length) s.cible = s.refus[0];
    s.cible = s.cible || lies[0] || rx[0];
    s.n = rx.indexOf(s.cible) + 1;
    return s;
  }
  function preview(s, id) { return s.previews.filter(function (p) { return p.pipeline === id; })[0] || {}; }
  function liaison(s, id) { return s.hubs.filter(function (h) { return h.pipeline === id; })[0] || null; }
  function depuis(d, id) {
    var j = (d.page.set.journal || []).filter(function (x) { return /liaison appairée/.test(x.what) && new RegExp("(^|[ ,])" + id.replace(/[.*+?^${}()|[\]\\]/g, "\\$&") + "([ ,;]|$)").test(x.what); })[0];
    return j ? Date.parse(j.at_utc) : null;
  }
  function baseDe(d, s, q) {
    var l = liaison(s, q.id);
    if (l && l.mountpoint) return l.mountpoint;
    var h = q.hub_link && hubHote(q.hub_link.url).replace(/:\d+$/, "");
    var o = h && (q.outputs || []).find(function (x) { return x.kind === "ntrip" && x.host === h; });
    if (o) return o.mountpoint;
    return q.hub_link ? "—" : (preview(s, q.id).mountpoints || [])[0] || "—";
  }
  function identite(t, source) {
    if (!source || typeof source.verified !== "boolean") return "";
    return VR.p(source.verified ? t.verifie : t.premiere, "margin:14px 0;font-size:14px;line-height:1.55");
  }
  function renommages(t, s) {
    return s.hubs.map(function (l) {
      var a = l.proposed, b = l.mountpoint;
      if (!a || !b || b.slice(0, a.length + 1).toLowerCase() !== a.toLowerCase() + "-" ||
          !/^[1-9]\d*$/.test(b.slice(a.length + 1)) || Number(b.slice(a.length + 1)) < 2) return "";
      return VR.p(t.nomPris(a, b), "margin:12px 0;overflow-wrap:anywhere");
    }).join("");
  }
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
    if (ev) return VR.blocVide(ev, lg, lg === "fr" ? d.page.rgErreur : "", "reglages-appairage.html", "c12");
    var max = (d.vigie && d.vigie.max_receivers) || 4;
    var lignes = s.rx.map(function (q, i) {
      var courant = s.flow && (s.flow.pipelines || []).includes(q.id);
      var refuse = s.refus.includes(q);
      var chip, quand = "—", act = "";
      if (refuse) chip = VR.chipc("err", t.acces);
      else if (courant && actif(s.vue)) chip = VR.chipc("warn", t.attente);
      else if (courant && s.vue === "refused") chip = VR.chipc("err", t.refuseeT);
      else if (courant && s.vue === "expired") chip = VR.chipc("err", t.cExpire);
      else if (q.hub_link) {
        var dj = depuis(d, q.id);
        chip = VR.chipc("ok", t.reliee); quand = dj ? jour(dj, lg) : t.inconnu;
      } else chip = VR.chipc("mut", t.pasReliee);
      if ((s.vue === "debut" || s.vue === "relie") && disponible(d, q) && (q.hub_link || q !== s.cible)) {
        act = '<a href="#" data-lien="' + esc(q.id) + '" style="color:var(--ink);text-decoration:underline;text-underline-offset:3px">' +
          esc(refuse ? t.reprendre : q.hub_link ? t.refaire : t.relierB) + "</a>";
      }
      return '<tr><td class="m">' + (i + 1) + "</td><td>" + esc(VR.libelle(d, q.id)) + '</td><td class="m">' + esc(baseDe(d, s, q)) + "</td><td>" + chip + '</td><td class="m">' + esc(quand) +
        "</td><td>" + act + "</td></tr>";
    }).join("");
    return VR.card("c12", VR.panelHead("hub", t.table) + '<div class="tbl"><table style="min-width:640px"><thead><tr>' + t.th.map(function (x) { return "<th>" + esc(x) + "</th>"; }).join("") +
      "</tr></thead><tbody>" + lignes + "</tbody></table></div>" + VR.p(t.libre(s.rx.length, max), "margin:12px 0 0;font-size:13px;color:var(--mut)"));
  }
  function actions(boutons) {
    return '<div style="display:flex;gap:10px;flex-wrap:wrap;margin-top:18px">' + boutons + "</div>";
  }
  function etape(texte) { return '<p role="status" style="margin:0 0 16px;font-weight:600;line-height:1.55">' + esc(texte) + "</p>"; }
  function champ(t, valeur) {
    return VR.fd({ label: t.adresse, value: VR.val("ap:host", valeur), k: "ap:host", hint: t.adresseHint,
      attrs: ' data-note autocomplete="off" spellcheck="false" autocapitalize="off" inputmode="url"' });
  }
  function avec(t, d, s) {
    if (s.rx.length < 2) return "";
    var autres = s.rx.filter(function (q) { return q !== s.cible && !q.hub_link && disponible(d, q); });
    return autres.length ? '<fieldset style="border:0;padding:0;margin:16px 0 0;min-width:0"><legend>' + esc(t.avec) + "</legend>" +
      autres.map(function (q) {
        return '<label style="display:flex;align-items:center;gap:10px;min-height:44px;font-size:14px"><input type="checkbox" data-avec="' + esc(q.id) + '"' +
          (VR.brouillon["ap:avec:" + q.id] ? " checked" : "") + "> " + esc(VR.libelle(d, q.id)) + "</label>";
      }).join("") + "</fieldset>" : "";
  }
  function contenu(lg, d, o) {
    var fr = lg === "fr", t = T[lg], s = etat(d), q = s.cible;
    if (s.vue === "supprime") {
      var absents = (s.flow.pipelines || []).filter(function (id) {
        return !s.rx.some(function (x) { return x.id === id; });
      });
      var retrait = VR.panelHead("stop", t.erreur) +
        '<p role="alert">' + esc(t.motifs.receiver_missing) + "</p>" +
        (absents.length ? VR.kv(t.recepteur, absents.join(", ")) : "") +
        (s.flow.automatic ? VR.p(t.arretSuppression, "margin:14px 0") : "") +
        actions(VR.btn(t.abandonner, "x", envoi ? "off" : "sec", ' data-ra="annuler"'));
      return VR.inks(VR.ph(t.h1, "", VR.chipc("err", t.erreur)) +
        '<div class="g">' + VR.card("c12", retrait) + "</div>" + restees(t, s)) + VR.zoneMessage();
    }
    if (!q) return VigieVue.sansRecepteur(lg, t.h1) + VR.inks(restees(t, s)) + VR.zoneMessage();
    // Le raccourci ne démarre jamais une demande et ne masque pas un suivi en cours.
    if (viserRemplacement && s.vue === "relie" && q.hub_link && !envoi) {
      versDebut = true;
      VR.brouillon["ap:rx"] = q.id;
      VR.brouillon["ap:host"] = "";
      s = etat(d); q = s.cible;
    }
    var nomRx = t.rx(s.n, VR.libelle(d, q.id));
    var chip, html = "", flow = s.flow || {};
    var url = flow.url || (confiance && confiance.url) || "";
    var refuse = s.refus.some(function (x) { return x === q || (flow.pipelines || []).includes(x.id); });
    var arret = flow.automatic ? VR.p(t.arret, "margin:14px 0;line-height:1.55") : "";
    var abandon = flow.automatic ? t.abandonner : t.annuler;
    if (actif(s.vue)) {
      var confirme = flow.saved === true || ["confirming", "confirmation_pending", "accepted"].includes(s.vue);
      var attend = s.vue === "waiting" && !confirme;
      var texte = attend ? motifService(t, flow, t.attenteService) : confirme ? t.confirmation : t.recu;
      var suite = confirme && flow.message_code && flow.message_code !== "confirming" ? motifService(t, flow, "") : "";
      if (suite) texte += " " + suite;
      var pv = preview(s, q.id);
      var ancien = flow.legacy === true && flow.code && s.vue === "pending";
      chip = VR.chipc("warn", confirme || attend ? t.enCours : t.cAttente);
      html = VR.card("c7", VR.panelHead("hub", t.enCours) + etape(texte) +
        (url ? VR.kv(t.hub, hubHote(url)) : "") + (attend ? "" : identite(t, flow)) +
        (ancien ? VR.p(t.ancien, "margin:12px 0") + code(t, flow.code, false) : "") +
        (confirme ? "" : arret + actions(VR.btn(abandon, "x", envoi ? "off" : "sec", ' data-ra="annuler"')))) +
        VR.card("c5", VR.panelHead("clock", t.ou) + etapes(t, lg, [
          { s: attend ? "attente" : "fait", t: attend ? t.envoyer : t.e1 },
          { s: attend ? "" : confirme ? "fait" : "attente", t: t.e3 }, { s: confirme ? "attente" : "", t: t.e4 }
        ]));
      if (!attend) {
        html += VR.card("c12", VR.panelHead("box", t.voit) + VR.kv(t.station, d.status && d.status.name || "—") +
          (flow.pipelines || []).map(function (id) {
            var p = preview(s, id);
            return VR.kv(t.recepteur, (p.receivers || [])[0] || VR.libelle(d, id)) + VR.kv(t.base, (p.mountpoints || [])[0] || "—");
          }).join("") + VR.kv(t.position, typeof pv.lat === "number" && typeof pv.lon === "number" ?
            VR.num(Math.abs(pv.lat), lg, 2) + "° " + (pv.lat >= 0 ? "N" : "S") + " · " +
            VR.num(Math.abs(pv.lon), lg, 2) + "° " + (pv.lon >= 0 ? "E" : fr ? "O" : "W") : t.sansPos) +
          VR.kv(t.logiciel, d.status && d.status.version || "—") + VR.p(t.voitNote, "margin:12px 0 0;font-size:13px;color:var(--mut)"));
      }
    } else if (s.vue === "ca_changed" || confiance) {
      chip = VR.chipc("err", t.erreur);
      html = VR.card("c12", VR.panelHead("stop", t.erreur) + '<p role="alert">' + esc(t.autorite) + "</p>" +
        VR.kv(t.hub, hoteMemorise(url)) + arret + actions((url ? VR.btn(t.retablir, "retry", envoi ? "off" : "danger", ' data-ra="confiance"') : "") +
          VR.btn(t.abandonner, "x", envoi ? "off" : "sec", ' data-ra="annuler"')));
    } else if (s.vue === "debut") {
      var hint = d.page.set.pairing_hint || {}, last = hoteMemorise(hint.last || (hint.known || [])[0] || "");
      var etatEnvoi = envoi ? t.envoi : d.page.rgErreur ? t.inconnu : d.status && d.status.logged_in ? t.aucune : t.connexion;
      chip = VR.chipc("mut", q.hub_link ? t.reliee : t.cDebut(s.n));
      html = VR.card("c7", VR.panelHead("hub", s.rx.length > 1 ? nomRx : t.relier) + etape(etatEnvoi) +
        champ(t, last) + avec(t, d, s) + (!disponible(d, q) ? VR.p(fr ? "Branchez le récepteur pour le relier." : "Connect the receiver first.", "margin:12px 0") : "") +
        actions(VR.btn(t.relierB, "arrow", envoi || !disponible(d, q) ? "off" : "pri", ' data-ra="relier"'))) +
        VR.card("c5", VR.panelHead("eye", t.comment) + etapes(t, lg, [
          { s: envoi ? "attente" : "", t: t.envoyer }, { s: "", t: t.e3 }, { s: "", t: t.e4 }
        ]) + VR.p(t.voitNote, "margin:12px 0 0;font-size:13px;color:var(--mut);line-height:1.5"));
    } else if (s.vue === "relie") {
      var n = s.rx.filter(function (x) { return x.hub_link; }).length, li = liaison(s, q.id), dj = depuis(d, q.id);
      var mem = souvenir();
      var rappel = mem && mem.legacy === true && mem.code && li && li.legacy !== false && li.url === mem.url && mem.pipelines && mem.pipelines.includes(q.id);
      chip = VR.chipc("ok", n ? t.cRelies(n) : t.reliee);
      html = VR.card("c7", (refuse ? VR.panelHead("stop", t.options(nomRx)) :
        VR.panelHead("check", t.relie(nomRx), dj ? jour(dj, lg) : "") +
        etape(t.reliee + ".") + renommages(t, s) + identite(t, li || flow)) +
        (rappel && !refuse ? VR.p(t.codeCompare(mem.code), "margin:12px 0") : "") +
        VR.kv(t.hub, hubHote((li || {}).url || url) || "—") + VR.kv(t.baseL, baseDe(d, s, q)) +
        VR.kv(t.cle, li && li.token ? t.cleGardee : t.cleAucune) +
        VR.kv(t.empreinte, li && li.ca_sha256 ? li.ca_sha256.slice(0, 11) + "…" + li.ca_sha256.slice(-11) : t.aucuneAc) +
        actions(VR.btn(refuse ? t.reprendre : t.refaire, "retry", refuse ? "pri" : "sec", ' data-ra="refaire"') + VR.btn(t.autreHub, "hub", "sec", ' data-ra="autre"'))) +
        VR.card("c5", VR.panelHead("user", t.peut, t.peutMeta) + (li ? VR.kv(t.d1, li.telemetry ? t.oui : t.non) + VR.kv(t.d2, li.reports ? t.oui : t.non) + VR.kv(t.d3, li.metadata ? t.oui : t.non) +
          VR.kv(t.d4, li.update ? t.oui : t.non) + VR.kv(t.d5, li.receiver_updates ? t.oui : t.non) : "") + VR.p(t.peutNote, "margin:12px 0 0;font-size:13px;color:var(--mut);line-height:1.5"));
    } else {
      var dec = flow.decision || {}, motif = dec.reason || flow.reason || dec.message || "";
      var refus = s.vue === "refused", expire = s.vue === "expired", annule = s.vue === "cancelled";
      var titre = refus ? t.parAdmin : expire ? t.cExpire : annule ? t.annulee : t.erreur;
      var detail = refus ? (motif ? t.motif(motif) : t.sansMotif) : expire ? t.expTxt : annule ? "" : motifService(t, flow, t.verifier);
      chip = VR.chipc("err", refus ? t.refuseeT : titre);
      html = VR.card("c12", VR.panelHead("stop", titre) + '<p role="alert" style="overflow-wrap:anywhere">' + esc(detail) + "</p>" +
        champ(t, hoteMemorise(url)) + (refus ? '<p><a class="repere-lien" href="reglages-station.html">' +
          (fr ? "Vérifier le nom de la station et du récepteur" : "Check the station and receiver names") + "</a></p>" : "") +
        arret + actions(VR.btn(refuse || flow.automatic || flow.message_code === "key_invalid" ? t.reprendre : t.relancer, "retry", envoi ? "off" : "pri", ' data-ra="relancer"') + VR.btn(t.abandonner, "x", envoi ? "off" : "sec", ' data-ra="annuler"')));
    }
    var sous = t.sous;
    if (refuse) {
      sous = s.refus.map(function (x) { return t.rx(s.rx.indexOf(x) + 1, VR.libelle(d, x.id)); }).join(" • ");
      chip = '<span data-acces-refuse>' + VR.chipc("err", t.acces) + "</span>";
    }
    var echec = echecDemande ? '<p class="p" role="alert">' +
      esc((fr ? "Demande non transmise à " : "Request not sent to ") + hubHote(echecDemande.url) + ". " +
        erreurLocale(lg, echecDemande.erreur)) + "</p>" : "";
    var page = VR.ph(t.h1, sous, chip) + echec + '<div class="g">' + html + tableau(t, lg, d, s) + "</div>" + restees(t, s);
    return VR.inks(page) + "\n<!-- vigie:ajouts -->\n" + ajouts(t, lg, d, s);
  }

  function ajouts(t, lg, d, s) {
    var h = VR.zoneMessage() + '<div class="g">';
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

  function suspendre() {
    clearTimeout(suivi);
    rafraichir = null;
  }
  // Une liaison peut être refusée juste après le redémarrage, ou la Station
  // avoir repris en arrière-plan une demande ou le retrait d’une ancienne. Ne redessiner que sur changement.
  function surveillerAcces(s, o) {
    var lecture = false;
    function programmer() {
      if (!document.hidden) suivi = setTimeout(verifier, s.aRevoir ? 3000 : 15000);
    }
    async function verifier() {
      if (lecture || rafraichir !== verifier || document.hidden || envoi) return;
      lecture = true;
      var changement = false;
      try {
        var r = await Promise.all([o.api("/api/status"), s.refus.length || s.restees.length ? o.api("/api/vigie/reglages") : null]);
        var pr = r[1] && r[1].pairing;
        changement = aRevoir(hubsDe(r[0])) !== s.aRevoir ||
          (pr && (pr.flow || JSON.stringify(pr.withdrawals || []) !== JSON.stringify(s.restees)));
      } catch (_) { changement = true; }
      lecture = false;
      if (rafraichir !== verifier || document.hidden || envoi) return;
      if (changement) o.rafraichir();
      else programmer();
    }
    rafraichir = verifier;
    programmer();
  }
  function suivre(s, d, o) {
    suspendre();
    if (envoi || o.muet()) return;
    if (!s.flow) {
      if ((s.vue === "relie" && s.hubs.length) || s.restees.length) surveillerAcces(s, o);
      return;
    }
    if (s.vue === "pending") {
      var f = s.flow;
      memo(f.legacy === true && f.code && f.url ? { legacy: true, code: f.code, url: f.url, pipelines: f.pipelines } : null);
    }
    var relance = d.page.poll && d.page.poll.state === "done" && d.page.poll.restart_in_s;
    if (!actif(s.vue) && !relance) return;
    rafraichir = o.rafraichir;
    var sec = Number(s.flow.poll_s);
    var delai = relance ? (Number(relance) * 1000 + 500) : (Number.isInteger(sec) && sec >= 3 && sec <= 300 ? sec : 3) * 1000;
    if (!document.hidden) suivi = setTimeout(function () { if (!document.hidden && !envoi) o.rafraichir(); }, delai);
  }

  function brancher(main, d, o) {
    var lg = o.langue(), t = T[lg], s = etat(d);
    redessiner = o.rendre;
    suivre(s, d, o);
    if (!s.cible && s.vue !== "supprime") return;
    var hote = main.querySelector('[data-k="ap:host"]');
    if (viserRemplacement) {
      viserRemplacement = false;
      if (hote) { hote.focus({ preventScroll: true }); hote.scrollIntoView({ block: "center" }); }
    }
    var on = function (act, fn) { main.querySelectorAll('[data-ra="' + act + '"]').forEach(function (b) { b.addEventListener("click", function () { fn(b); }); }); };
    VR.brancherChamps(main, o);
    main.querySelectorAll("[data-avec]").forEach(function (c) {
      c.addEventListener("change", function () { VR.brouillon["ap:avec:" + c.dataset.avec] = c.checked; });
    });
    function poster(action, corps) { return o.api("/api/pairing/" + action, { methode: "POST", corps: corps }); }
    function oublier() {
      memo(null);
      VR.oublier("ap:");
      echecDemande = null;
      confiance = null;
      versDebut = false;
    }
    async function demarrer(host, ids, relancer, reset) {
      if (envoi || !ids.length || o.muet()) return;
      var url = adresse(host, reset);
      if (!url) { VR.annoncer(o, host && host.trim() ? t.incorrecte : t.saisie, "err"); return; }
      var lies = ids.filter(function (id) {
        return liaison(s, id) || s.rx.some(function (q) { return q.id === id && q.hub_link; });
      });
      if (reset && !window.confirm(t.accord(url))) return;
      if (lies.length && !window.confirm(t.remplacer(lies.join(", "), url))) return;
      var corps = { url: url, pipeline: ids[0], pipelines: ids, replace: lies.length > 0 };
      if (reset) corps.reset_trust = true;
      envoi = true;
      echecDemande = null;
      VR.annoncer(o, "", "");
      try {
        // Sur le même hub, la nouvelle demande prend la place de l’ancienne.
        if (relancer && s.flow && s.flow.state !== "done") {
          var retrait = resteAuHub(t, await poster("cancel", {}));
          if (retrait && adresse(s.flow.url, true) !== url) VR.annoncer(o, retrait, "");
        }
        var reponse = await poster("start", corps);
        oublier();
        // L’accord peut arriver dès la révélation. Le processus qui le renvoie
        // a encore les anciens réglages en mémoire jusqu’au redémarrage.
        if (reponse && reponse.state === "done" && reponse.restart_in_s) {
          await new Promise(function (fin) { setTimeout(fin, Number(reponse.restart_in_s) * 1000 + 500); });
        }
        // La réponse à la demande ne remplace pas l’état lu sur la Station.
        // Garder le verrou jusqu’à cette relecture, même sur un double clic.
        await o.rafraichir();
        envoi = false;
        o.rendre();
      } catch (e) {
        envoi = false;
        if (e.code === "ca_changed") confiance = { url: url, pipelines: ids };
        else echecDemande = { url: url, erreur: e };
        o.rendre();
        var message = main.querySelector("p[role=alert]");
        if (message) message.scrollIntoView({ block: "center" });
      }
    }
    on("annuler", async function () {
      if (envoi || o.muet()) return;
      if (s.flow && s.flow.automatic && !window.confirm(s.vue === "supprime" ? t.arretSuppression : t.confirmerArret)) return;
      envoi = true;
      o.rendre();
      try {
        var reste = s.flow && s.flow.state !== "done" ? resteAuHub(t, await poster("cancel", {})) : "";
        oublier();
        await o.rafraichir();
        envoi = false;
        VR.annoncer(o, reste, "");
      } catch (e) {
        envoi = false;
        VR.annoncer(o, erreurLocale(lg, e), "err");
        o.rafraichir();
      }
    });
    if (s.vue === "supprime") return;
    on("relier", function () {
      var ids = [s.cible.id];
      main.querySelectorAll("[data-avec]").forEach(function (c) { if (c.checked) ids.push(c.dataset.avec); });
      demarrer(hote.value, ids);
    });
    if (hote) hote.addEventListener("keydown", function (ev) {
      if (ev.key !== "Enter" || ev.isComposing || ev.repeat) return;
      var bouton = main.querySelector('[data-ra="relier"],[data-ra="relancer"]');
      if (bouton) { ev.preventDefault(); bouton.click(); }
    });
    on("relancer", function () { demarrer(hote.value, (s.flow && s.flow.pipelines) || [s.cible.id], true); });
    on("confiance", function () {
      var c = confiance || s.flow;
      if (c && (confiance || c.state === "ca_changed")) demarrer(c.url, c.pipelines, true, true);
    });
    function refaire(q) {
      var l = liaison(s, q.id) || q.hub_link;
      if (l && l.url) demarrer(hoteMemorise(l.url), [q.id]);
    }
    function choisir(q) {
      oublier();
      VR.brouillon["ap:rx"] = q.id;
      VR.brouillon["ap:host"] = "";
      versDebut = true;
      o.rendre();
      var champ = main.querySelector('[data-k="ap:host"]');
      if (champ) { champ.focus({ preventScroll: true }); champ.scrollIntoView({ block: "center" }); }
    }
    on("refaire", function () { refaire(s.cible); });
    on("autre", function () { choisir(s.cible); });
    main.querySelectorAll("[data-lien]").forEach(function (a) {
      a.addEventListener("click", function (ev) {
        ev.preventDefault();
        var q = s.rx.find(function (x) { return x.id === a.dataset.lien; });
        if (q && !envoi) { if (q.hub_link) refaire(q); else choisir(q); }
      });
    });
    main.querySelectorAll('[data-form="liaison"] [role="switch"]').forEach(function (sw) {
      VR.brancherSwitch(sw, function () {
        if (!s.flow) suspendre();
        sw.setAttribute("aria-checked", sw.getAttribute("aria-checked") === "true" ? "false" : "true");
      });
    });
    on("liaison", function (b) {
      var sec = b.closest("section"), f = VR.lire(sec);
      VR.appliquer(o, lg, [{ op: "hub_set", pipeline: sec.getAttribute("data-pipeline"), url: sec.getAttribute("data-url"), telemetry: !!f.telemetry, receiver_updates: !!f.receiver_updates }]).catch(function () { /* affiché */ });
    });
    on("retirerLiaison", function (b) {
      if (!s.flow) suspendre();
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
      function lecture(relireStatut) {
        return Promise.all([api("/api/settings"), lire("/api/vigie/reglages"), relireStatut ? api("/api/status") : null]).then(function (r) {
          return { set: r[0], rg: r[1] && !r[1].erreur ? r[1] : null, rgErreur: r[1] && r[1].erreur ? r[1].erreur : null, statut: r[2], poll: null };
        });
      }
      return lecture(false).then(function (pg) {
        var flow = pg.rg && pg.rg.pairing && pg.rg.pairing.flow;
        if (!flow || !actif(flow.state || "pending") || envoi || document.hidden) return pg;
        return api("/api/pairing/poll", { methode: "POST", corps: {} }).then(function (p) {
          pg.poll = p; return pg;
        }, function (x) {
          if (x instanceof Vigie.Muet) throw x;
          // Une autre page ou le service a pu terminer la demande entre
          // les deux appels. Relire une fois, sans réinterroger la demande.
          if (x.code === "no_pairing") return lecture(true);
          // La Station assure les reprises et respecte Retry-After. La page
          // ne réémet jamais une demande à la suite d’une erreur de lecture.
          var etape = x.code === "ca_changed" ? "ca_changed" :
            x.code === "pairing_busy" || x.statut === 429 || x.statut >= 500 ? "waiting" : "error";
          var motif = x.statut === 429 ? "rate_limit" : x.code === "pairing_busy" ? "busy" : x.statut >= 500 ? "retry" : x.code;
          pg.poll = { state: etape, message: x.message, message_code: motif };
          return pg;
        });
      });
    },
    contenu: contenu, brancher: brancher
  });
})();

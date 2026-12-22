// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : la fenêtre du mot de passe (PAGE SANS DESSIN, composants de
// composants.js). Fonctions de l'ancien écran (crates/station-core/src/ui/common.js : ask,
// resetFromLink, toggleSession), toutes reprises :
//   - première visite : choisir le mot de passe (deux fois, 8 caractères au moins), « Plus tard » ;
//     seulement depuis le réseau local, en accès direct (sinon la Station refuse et la page le dit) ;
//   - se connecter (« Annuler ») ; « Mot de passe oublié ? » : la commande de la machine, et le lien
//     par courriel quand le courriel des alertes est réglé ;
//   - nouveau mot de passe par le lien du courriel (#reinitialiser=<jeton>) ;
//   - se déconnecter.
// Routes : GET /api/login, POST /api/login, /api/login/setup, /api/login/forgot, /api/login/reset,
// /api/logout ; nom de la Station : GET /api/status (protégé si la lecture l'est : « — »). Session,
// limites d'essais et hachage : ceux de la Station, rien n'est gardé ici.
// ?retour=<page Vigie> : uniquement une page embarquée, avec éventuellement son ancre de navigation.
/* global SM, VIGIE_PAGES, Vigie */
(function () {
  "use strict";
  var T = {
    fr: {
      titre: "Mot de passe", page: "Mot de passe de la station",
      intro: "Un seul mot de passe protège les changements de la station. Il est demandé une fois par appareil, jusqu'à « Se déconnecter ».",
      etat: "Connexion", configure: "Mot de passe choisi", oui: "oui", non: "non", appareil: "Cet appareil",
      connecte: "connecté", pasConnecte: "pas connecté", lecture: "Lecture des pages", protegee: "protégée par le mot de passe",
      libre: "libre", secours: "Mot de passe oublié", parCourriel: "machine ou courriel des alertes", parMachine: "machine seulement",
      choisir: "Choisir le mot de passe", entrer: "Se connecter", sortir: "Se déconnecter", retour: "Revenir à la station",
      distant: "Aucun mot de passe n'est encore choisi",
      distantX: "Le mot de passe se crée depuis le réseau local de la station, en accès direct (pas à travers un relais). Ouvrez cette page depuis un appareil branché sur le même réseau que la station.",
      sorti: "Déconnecté de cet appareil.", entre: "Connecté sur cet appareil.",
      lien: "Lien de réinitialisation", lienX: "Ce lien sert une seule fois et vaut 30 minutes.", nomTitre: "Mot de passe"
    },
    en: {
      titre: "Password", page: "Station password",
      intro: "A single password protects changes to the station. It is asked once per device, until \"Sign out\".",
      etat: "Sign-in", configure: "Password chosen", oui: "yes", non: "no", appareil: "This device",
      connecte: "signed in", pasConnecte: "not signed in", lecture: "Reading the pages", protegee: "protected by the password",
      libre: "open", secours: "Forgotten password", parCourriel: "machine or alert email", parMachine: "machine only",
      choisir: "Choose the password", entrer: "Sign in", sortir: "Sign out", retour: "Back to the station",
      distant: "No password has been chosen yet",
      distantX: "The password is created from the station's local network, with direct access (not through a relay). Open this page from a device on the same network as the station.",
      sorti: "Signed out on this device.", entre: "Signed in on this device.",
      lien: "Reset link", lienX: "This link works once and lasts 30 minutes.", nomTitre: "Password"
    }
  };
  var S = { login: null, nom: null, msg: null, ouvert: false };
  var jeton = (/^#reinitialiser=([0-9a-f]{20,80})$/.exec(location.hash) || [])[1] || null;
  var retour = (function () {
    var r = new URLSearchParams(location.search).get("retour");
    var m = r && /^([a-z0-9-]+\.html)(?:#[a-z][a-z0-9-]{0,47})?$/.exec(r);
    return m && m[1] !== "connexion.html" && VIGIE_PAGES.indexOf(m[1]) !== -1 ? r : null;
  })();

  function contenu(lg) {
    var t = T[lg], l = S.login, h = SM.entetePage(t.page, SM.esc(t.intro), "");
    if (!l) { return h; }
    var corps = SM.kv([[t.configure, l.configured ? t.oui : t.non], [t.appareil, l.logged_in ? t.connecte : t.pasConnecte],
      [t.lecture, l.read_protected ? t.protegee : t.libre], [t.secours, l.forgot_email ? t.parCourriel : t.parMachine]]);
    var b = "";
    if (l.logged_in) { b = SM.bouton(t.sortir, { id: "cx-sortir" }) + SM.bouton(t.retour, { id: "cx-retour", genre: "principal" }); }
    else if (l.configured) { b = SM.bouton(t.entrer, { id: "cx-entrer", genre: "principal", icone: "cadenas" }); }
    else if (l.setup_allowed) { b = SM.bouton(t.choisir, { id: "cx-choisir", genre: "principal", icone: "cadenas" }); }
    var m = !l.configured && !l.setup_allowed ? SM.message("warn", t.distant, SM.esc(t.distantX))
      : S.msg ? SM.message(S.msg[0], S.msg[1], "") : "";
    corps += '<div style="margin-top:16px">' + SM.boutons(b) + "</div>" + (m ? '<div style="margin-top:16px" role="status">' + m + "</div>" : '<div role="status"></div>');
    return Vigie.boutonFonctions(lg) + h + SM.grille(SM.panneau({ col: "c7", icone: "cadenas", titre: t.etat, corps: corps, id: "cx-etat" }));
  }
  function relire() {
    return Promise.all([SM.brut("/api/login").catch(function () { return null; }), SM.brut("/api/status").catch(function () { return null; })])
      .then(function (r) { S.login = r[0]; S.statut = r[1]; S.nom = r[1] && typeof r[1].name === "string" ? r[1].name : null; coq.rendre(); });
  }
  function ouvrir(genre) {
    if (S.ouvert) { return; }
    S.ouvert = true;
    SM.connexion(genre, { jeton: jeton, oubli: location.hash === "#oubli" }).then(function (ok) {
      S.ouvert = false;
      if (genre === "reset") { jeton = null; }
      if (ok && retour) { location.assign(retour); return; }
      if (ok) { S.msg = ["ok", T[SM.langue()].entre]; }
      relire();
    });
  }
  function brancher(main) {
    var index = main.querySelector(".fonctions");
    if (index) { index.addEventListener("click", function () {
      Vigie.fonctions(index, SM.langue(), { status: S.statut, vigie: S.statut });
    }); }
    var e = main.querySelector("#cx-entrer"), c = main.querySelector("#cx-choisir"), s = main.querySelector("#cx-sortir"), r = main.querySelector("#cx-retour");
    if (e) { e.addEventListener("click", function () { ouvrir("login"); }); }
    if (c) { c.addEventListener("click", function () { ouvrir("setup"); }); }
    if (r) { r.addEventListener("click", function () { location.assign(retour || "accueil.html"); }); }
    if (s) {
      s.addEventListener("click", function () {
        SM.brut("/api/logout", { methode: "POST", corps: {} }).catch(function () { return null; }).then(function () {
          S.msg = ["info", T[SM.langue()].sorti];
          return relire();
        }).then(function () { var x = document.getElementById("cx-entrer"); if (x) { x.focus(); } });
      });
    }
  }
  var coq = SM.autonome({ titre: { fr: "RTKC Station — " + T.fr.titre, en: "RTKC Station — " + T.en.titre },
    nom: function (lg) { return S.nom || T[lg].nomTitre; }, contenu: contenu, brancher: brancher });
  window.addEventListener("hashchange", function () {
    if (location.hash === "#oubli" && S.login && S.login.configured && !S.login.logged_in) { ouvrir("login"); }
  });
  relire().then(function () {
    var l = S.login;
    if (!l) { return; }
    // Lien du courriel d'abord ; première visite : créer le mot de
    // passe ; sinon, pas connecté : se connecter.
    if (jeton) { ouvrir("reset"); }
    else if (!l.configured && l.setup_allowed) { ouvrir("setup"); }
    else if (l.configured && !l.logged_in) { ouvrir("login"); }
  });
})();

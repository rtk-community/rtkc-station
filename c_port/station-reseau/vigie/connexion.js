// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : la fenêtre du mot de passe (PAGE SANS DESSIN, composants de
// composants.js). Le premier choix du mot de passe est aussi accessible ici
// quand la lecture des autres pages est déjà protégée.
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
      intro: "La connexion est nécessaire à distance et peut être activée sur le réseau local.",
      etat: "Connexion", configure: "Mot de passe choisi", oui: "oui", non: "non", appareil: "Cet appareil",
      connecte: "connecté", pasConnecte: "pas connecté", lecture: "Lecture des pages", protegee: "protégée par le mot de passe",
      libre: "libre", secours: "Mot de passe oublié", parCourriel: "machine ou courriel des alertes", parMachine: "machine seulement",
      entrer: "Se connecter", choisir: "Choisir un mot de passe", sortir: "Se déconnecter", retour: "Revenir à la station",
      distant: "Accès à distance : choisissez d'abord un mot de passe depuis le réseau local",
      distantX: "Le mot de passe se crée depuis le réseau local de la station, en accès direct (pas à travers un relais). Ouvrez cette page depuis un appareil branché sur le même réseau que la station. Depuis un autre réseau ou avec Docker, choisissez-le sur la machine : « sudo rtkc-station --reset-password », ou « docker exec -it <conteneur> rtkc-station --reset-password », puis « docker restart <conteneur> ».",
      sorti: "Déconnecté de cet appareil.", entre: "Connecté sur cet appareil.",
      lien: "Lien de réinitialisation", lienX: "Ce lien sert une seule fois et vaut 30 minutes.", nomTitre: "Mot de passe"
    },
    en: {
      titre: "Password", page: "Station password",
      intro: "Sign-in is required for remote access and can be enabled on the local network.",
      etat: "Sign-in", configure: "Password chosen", oui: "yes", non: "no", appareil: "This device",
      connecte: "signed in", pasConnecte: "not signed in", lecture: "Reading the pages", protegee: "protected by the password",
      libre: "open", secours: "Forgotten password", parCourriel: "machine or alert email", parMachine: "machine only",
      entrer: "Sign in", choisir: "Choose a password", sortir: "Sign out", retour: "Back to the station",
      distant: "Remote access: choose a password on the local network first",
      distantX: "The password is created from the station's local network, with direct access (not through a relay). Open this page from a device on the same network as the station. From another network or with Docker, choose it on the machine: \"sudo rtkc-station --reset-password\", or \"docker exec -it <container> rtkc-station --reset-password\", then \"docker restart <container>\".",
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
    var corps = SM.kv([[t.configure, l.configured && !l.origine ? t.oui : t.non], [t.appareil, l.logged_in && !(l.has_session === false && l.configured && !l.origine) ? t.connecte : t.pasConnecte],
      [t.lecture, l.read_protected || (l.configured && !l.logged_in) ? t.protegee : t.libre], [t.secours, l.forgot_email ? t.parCourriel : t.parMachine]]);
    var b = "";
    if (l.setup_allowed && !l.remote_blocked) { b = SM.bouton(t.choisir, { id: "cx-choisir", genre: "principal", icone: "cadenas" }); }
    if (l.logged_in) { b += (l.has_session === false && l.configured && !l.origine ? SM.bouton(t.entrer, { id: "cx-entrer", icone: "cadenas" }) : "") + (l.has_session === false ? "" : SM.bouton(t.sortir, { id: "cx-sortir" })) + SM.bouton(t.retour, { id: "cx-retour", genre: "principal" }); }
    else if (!l.remote_blocked && l.configured) { b = SM.bouton(t.entrer, { id: "cx-entrer", genre: "principal", icone: "cadenas" }); }
    var m = l.remote_blocked ? SM.message("warn", t.distant, SM.esc(t.distantX))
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
    var e = main.querySelector("#cx-entrer"), s = main.querySelector("#cx-sortir"), r = main.querySelector("#cx-retour");
    var choix = main.querySelector("#cx-choisir");
    if (choix) { choix.addEventListener("click", function () { ouvrir("setup"); }); }
    if (e) { e.addEventListener("click", function () { ouvrir("login"); }); }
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
    if (location.hash === "#oubli" && S.login && !S.login.remote_blocked && S.login.configured && !S.login.logged_in) { ouvrir("login"); }
  });
  relire().then(function () {
    var l = S.login;
    if (!l) { return; }
    if (jeton) { ouvrir("reset"); }
    else if (!l.remote_blocked && l.configured && !l.logged_in) { ouvrir("login"); }
  });
})();

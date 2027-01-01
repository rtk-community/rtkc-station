// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : coquille commune des pages. Écrit l'en-tête, les onglets et les
// sous-onglets des dessins (gabarits.js, tiré des dessins par tools/vigie_gabarits.py), remplis avec
// les données de la Station : nom (réglage [station] name), code court (/api/vigie : réglage propre
// au C, sinon premier point de montage), heure de l'appareil, alertes en cours (diagnostics des
// agents, /api/agents), compte (mot de passe de la Station). Chaque page donne ses données et son
// contenu (Vigie.page) ; la coquille les relit à intervalle régulier, seulement quand l'onglet est
// affiché, et ne redessine que ce qui a changé (rendu partiel, c_port/docs/station-vigie-rendu-partiel.md).
//
// Règle (décision D6 du 16/12/2026) : le dessin donne le design, les données sont celles de la
// Station. Aucune valeur fictive des dessins n'est écrite ici.
//
// Toutes les fonctions sont offertes à toutes les Stations (décision du propriétaire du 16/12/2026 :
// plus de mode simple ni pro), jusqu'à 4 récepteurs. Les sous-onglets « par récepteur » (Réglages,
// Enregistrements) suivent les vraies chaînes de la Station.
//
// Le contenu n'est écrit que dans le bloc de la langue affichée (un seul élément par identifiant) ;
// au changement de langue (menu « Affichage »), il passe dans l'autre bloc. Station injoignable
// (aucune réponse, ou 502/503/504 sans réponse JSON de la Station) : les dernières valeurs restent,
// dans la zone « dernières valeurs reçues » du dessin, et un nouvel essai part toutes les 2
// secondes (dessin accueil-injoignable.html). Lecture protégée par mot de passe (401) : à l'ouverture,
// la page Vigie de connexion (connexion.html?retour=<page>) ; ensuite, la fenêtre du mot de passe
// s'ouvre sur la page en place, sans rien perdre de ce qui y est saisi.
/* global SM, VIGIE_GABARITS, VIGIE_PAGES */
var Vigie = (function () {
  "use strict";
  var G = VIGIE_GABARITS;
  var RELANCE_MS = 2000;

  // Pages Vigie intégrées au programme (pages.js, écrit à la construction) : toutes les pages des
  // onglets et sous-onglets en font partie (contrôle tools/vigie_liens_anciens.py).
  var FAITES = {};
  (typeof VIGIE_PAGES !== "undefined" ? VIGIE_PAGES : []).forEach(function (n) { FAITES[n] = true; });
  // Adresse d'une page Vigie (gardée pour les pages qui l'appellent) : la page elle-même.
  function adresse(page) { return page; }
  // connexion par la page Vigie, avec la page où revenir.
  function pageCourante() { var m = /\/vigie\/([a-z0-9-]+\.html)$/.exec(location.pathname); return m ? m[1] : null; }
  function connexion() {
    var p = pageCourante();
    // Conserver les ancres de navigation (#r3, #ajout-recepteur), jamais les paramètres ou jetons.
    var ancre = /^#[a-z][a-z0-9-]{0,47}$/.test(location.hash) ? location.hash : "";
    return "/vigie/connexion.html" + (p && p !== "connexion.html" ? "?retour=" + encodeURIComponent(p + ancre) : "");
  }

  var TXT = {
    fr: {
      alertes: function (n) { return "Alertes : " + n + " en cours"; },
      recepteur: function (k, l) { return nomRecepteur("Récepteur " + k, l); },
      perime: function (h) { return "Dernières valeurs reçues à " + h + ", peut-être dépassées"; },
      stale: function (h) { return "Dernières valeurs reçues à " + h + ". Elles sont peut-être dépassées."; },
      connecte: "Connecté avec le mot de passe de la Station", pasConnecte: "Pas connecté",
      sortir: "Se déconnecter", entrer: "Se connecter", fermer: "Fermer", compte: "Compte",
      alertesInconnues: "Alertes : inconnues",
      sansMdp: "Aucun mot de passe n'est choisi : toute personne de votre réseau peut changer les réglages.", choisirMdp: "Choisir le mot de passe",
      preuveL: "Un mot de passe déjà enregistré dans cette station",
      preuveX: "Cette station contient déjà des mots de passe. Pour confirmer qu'elle est à vous, retapez l'un d'eux, au choix : ",
      preuveMachine: "Cette station contient déjà des mots de passe qui ne peuvent pas être retapés ici. Choisissez celui de la station sur la machine.",
      preuves: { source: "source", caster: "caster", local_caster: "caster de la station", ntfy: "adresse ntfy", ntfy_token: "jeton ntfy", webhook: "adresse du webhook",
        webhook_token: "jeton du webhook", telegram: "jeton du robot Telegram", email: "mot de passe du courriel", snmp: "communauté SNMP", hub: "jeton du hub", old: "mot de passe d'un ancien réglage" },
      alertesPourquoi: "Alertes inconnues : la Station n'a pas donné la liste de ses alertes (/api/agents sans réponse lisible)."
    },
    en: {
      alertes: function (n) { return "Alerts: " + n + " active"; },
      recepteur: function (k, l) { return nomRecepteur("Receiver " + k, l); },
      perime: function (h) { return "Last values received at " + h + ", possibly out of date"; },
      stale: function (h) { return "Last values received at " + h + ". They may be out of date."; },
      connecte: "Signed in with the Station password", pasConnecte: "Not signed in",
      sortir: "Sign out", entrer: "Sign in", fermer: "Close", compte: "Account",
      alertesInconnues: "Alerts: unknown",
      sansMdp: "No password has been chosen: anyone on your network can change the settings.", choisirMdp: "Choose the password",
      preuveL: "A password already saved in this station",
      preuveX: "This station already holds passwords. To confirm that it is yours, retype any one of them: ",
      preuveMachine: "This station already holds passwords that cannot be retyped here. Choose the station password on the machine.",
      preuves: { source: "source", caster: "caster", local_caster: "station caster", ntfy: "ntfy address", ntfy_token: "ntfy token", webhook: "webhook address",
        webhook_token: "webhook token", telegram: "Telegram bot token", email: "email password", snmp: "SNMP community", hub: "hub token", old: "password from an earlier setting" },
      alertesPourquoi: "Alerts unknown: the Station did not give its list of alerts (/api/agents without a readable answer)."
    }
  };

  function esc(s) {
    return String(s === null || s === undefined ? "" : s).replace(/&/g, "&amp;").replace(/</g, "&lt;")
      .replace(/>/g, "&gt;").replace(/"/g, "&quot;");
  }
  // Réutiliser uniquement les formats, jamais les mesures ou les textes de la station.
  var formats = Object.create(null);
  function nombre(n, lg, dec) {
    if (typeof n !== "number" || !isFinite(n)) { return "—"; }
    var loc = lg === "en" ? "en-GB" : "fr-FR", cle = loc + ":" + dec;
    if (!formats[cle]) {
      var o = dec === undefined ? {} : { minimumFractionDigits: dec, maximumFractionDigits: dec };
      formats[cle] = new Intl.NumberFormat(loc, o);
    }
    return formats[cle].format(n);
  }
  function remplir(g, v) {
    return g.replace(/\{\{([A-Z_]+)\}\}/g, function (m, k) { return Object.prototype.hasOwnProperty.call(v, k) ? v[k] : m; });
  }
  function langue() { return document.documentElement.lang === "en" ? "en" : "fr"; }
  function deux(n) { return String(n).padStart(2, "0"); }
  function heureMinute(d) { return deux(d.getHours()) + ":" + deux(d.getMinutes()); }
  function heureSeconde(d) { return heureMinute(d) + ":" + deux(d.getSeconds()); }
  // « dim. 6 déc. 2026 · 10:29 » ; « Sun 6 Dec 2026 · 10:29 » (heure de l'appareil).
  function horloge(d, lg) {
    var p = {};
    new Intl.DateTimeFormat(lg === "en" ? "en-GB" : "fr-FR", { weekday: "short", day: "numeric", month: "short", year: "numeric" })
      .formatToParts(d).forEach(function (x) { p[x.type] = x.value; });
    var mois = lg === "en" ? String(p.month).slice(0, 3) : p.month;
    return p.weekday + " " + p.day + " " + mois + " " + p.year + " · " + heureMinute(d);
  }

  // Mot de passe d'origine encore en service : rappel de l'accueil (avec le lien) et de la carte
  // « Mots de passe ». Ni alerte, ni pastille, ni courriel ; rien n'est bloqué. `m` : réponse de
  // GET /api/vigie/mots-de-passe (visiteur connecté), ou null.
  // Demande la session : lue seulement pour un visiteur connecté (sinon null, sans quitter la page).
  function lireMotsDePasse(statut) {
    return statut.then(function (s) { return s && s.logged_in ? lire("/api/vigie/mots-de-passe") : null; });
  }

  // ---- appels à la Station
  var etat = { donnees: null, recu: null, redemarrage: null, muet: false, def: null, minuterie: 0 };
  function Muet(statut) { this.statut = statut; }
  function relance() { return !!etat.redemarrage && Date.now() < etat.redemarrage.fin; }

  // Geste protégé : la fenêtre du mot de passe (composants.js), chargée au premier besoin.
  var composants = null;
  function identifier(geste) {
    if (typeof SM !== "undefined") { return SM.connexion("login", { geste: geste }); }
    composants = composants || new Promise(function (resolve, reject) {
      var s = document.createElement("script");
      s.src = "composants.js";
      s.onload = resolve;
      s.onerror = function () { composants = null; s.remove(); reject(new Muet(0)); };
      document.head.appendChild(s);
    });
    return composants.then(function () { return SM.connexion("login", { geste: geste }); });
  }
  // Vrai si cet appareil a une session, au besoin après la fenêtre du mot de passe.
  function session() {
    return api("/api/login").then(function (l) { return !!(l && l.has_session) || identifier(true); });
  }

  // Session terminée pendant que la page est ouverte. Fenêtre fermée sans se connecter : la page reste
  // telle quelle, ses relectures attendent, et la fenêtre ne revient qu'au prochain bouton utilisé.
  var renonce = false, lectures = [];
  function plusTard(chemin, o) {
    return new Promise(function (resolve) { lectures.push(function () { resolve(api(chemin, o)); }); });
  }
  document.addEventListener("vigie:connecte", function () {
    var l = lectures;
    lectures = []; renonce = false;
    l.forEach(function (f) { f(); });
  });
  document.addEventListener("click", function (ev) {
    if (renonce && ev.target.closest && ev.target.closest("button,a,[role=button],[role=switch]") && !ev.target.closest("#sm-connexion")) { renonce = false; }
  }, true);
  var SANS_SESSION = { session_required: true, login_required: true, login_setup_required: true };
  function api(chemin, o) {
    return appeler(chemin, o).catch(function (e) {
      if (!e || e.statut !== 401 || !SANS_SESSION[e.code]) { throw e; }
      var lecture = !o || !o.methode || o.methode === "GET";
      if (lecture && renonce) { return plusTard(chemin, o); }
      return identifier(!lecture).then(function (ok) {
        if (ok) { return appeler(chemin, o); }
        renonce = true;
        if (lecture) { return plusTard(chemin, o); }
        e.message = langue() === "fr" ? "Rien n'a changé : cette action demande le mot de passe de la station." :
          "Nothing has changed: this action requires the station password.";
        e.renonce = true;
        throw e;
      });
    });
  }
  function appeler(chemin, o) {
    o = o || {};
    var init = { method: o.methode || "GET", credentials: "same-origin", cache: "no-store", headers: { accept: "application/json" } };
    if (o.codeMaintenance && chemin.indexOf("/api/setup/receiver/") === 0) init.headers["X-Setup-Code"] = o.codeMaintenance;
    if (o.corps !== undefined) { init.headers["content-type"] = "application/json"; init.body = JSON.stringify(o.corps); }
    return fetch(chemin, init).then(function (r) {
      return r.text().then(function (t) {
        var j = null;
        try { j = t ? JSON.parse(t) : null; } catch (e) { j = null; }
        if ((r.status === 0 || r.status === 502 || r.status === 503 || r.status === 504) && !(j && typeof j.code === "string")) { throw new Muet(r.status); }
        // Lecture protégée sans session, rien d'affiché encore : la page Vigie de connexion demande le
        // mot de passe, puis ramène à cette page.
        if (r.status === 401 && !etat.donnees && (!o.methode || o.methode === "GET")) {
          location.assign(connexion());
          return new Promise(function () { /* la page s'en va */ });
        }
        if (!r.ok) {
          var err = new Error(j && j.code === "disk_silent" && langue() === "en" ? "the recordings disk has stopped responding" + (/suppression/.test(j.error) ? ": the requested deletion may still take place once it is back" : "") : (j && j.error) || ("HTTP " + r.status));
          err.statut = r.status; err.code = j && j.code; err.corps = j;
          throw err;
        }
        // restart_in_s indique le délai AVANT l’arrêt. La remise en service demande encore quelques secondes.
        if (init.method === "POST" && j && j.applied !== false && Number(j.restart_in_s) > 0) {
          etat.redemarrage = { fin: Date.now() + 30000, apres: Date.now() + 1000 * Number(j.restart_in_s), coupure: false };
        }
        return j;
      });
    }, function () { throw new Muet(0); });
  }
  function lire(chemin) { return api(chemin).catch(function (e) { if (e instanceof Muet) { throw e; } return null; }); }

  // ---- données communes
  function nomRecepteur(nom, libelle) {
    return libelle && String(libelle).trim().toLowerCase() !== nom.toLowerCase() ? nom + " · " + libelle : nom;
  }
  function chaines(d) { return d && d.vigie && Array.isArray(d.vigie.pipelines) ? d.vigie.pipelines : []; }
  // Les vues de mesure incluent les chaînes dérivées. Réglages et Entretien
  // numérotent uniquement les entrées physiques, dans le même ordre que /api/settings.
  function physiques(d) {
    return chaines(d).filter(function (p) { return !p.derived; });
  }
  // Place des enregistrements (classes « place.… » de st_agents.c) : seuls constats que la Station donne en français et que la
  // page traduit, d'après leur classe.
  var PLACE_EN = {
    "pilier.ecart": ["The measured position is drifting from the declared position", "Broadcasting continues.", "Check the antenna mount, then the declared position"],
    "pilier.saut": ["The antenna has moved suddenly", "Broadcasting continues with the declared position.", "Check the antenna mount, then the declared position"],
    "config.refusee": ["Settings refused", "The Station is not running with station.toml.", "See the box at the top of the page"],
    "maj.suspendue": ["Updates suspended", "Check the disk or the last installation, then restart the Station.", "Streaming continues"],
    "place.pause": ["Recordings paused: disk almost full", "Streaming continues. The recordings will resume on their own when there is space again."],
    "place.absent": ["Recordings paused: disk missing", "Streaming continues, and nothing is written in its place. Reconnect the disk."],
    "place.muet": ["Recordings disk not responding", "Broadcasting continues, and the measurements are waiting in memory. If the disk stays away for long, the newest measurements will be lost. Check the disk and its cable."],
    "place.bientot_pause": ["Recordings will pause soon", "The recordings disk is filling up. No day is deleted to make room. Free up space."],
    "place.bientot_efface": ["Oldest days will be deleted soon", "The recordings disk is filling up. Copy what you want to keep."],
    "place.efface": ["Oldest days deleted", "The recordings disk is almost full: the oldest days are being deleted, as you chose."],
    "place.rempli": ["Recordings disk full", "Deleting the old days would not free enough space: the others are kept. Free up space."]
  };
  function constat(x) {
    var t = x && langue() === "en" ? PLACE_EN[x["class"]] : null;
    return t ? Object.assign({}, x, { title: t[0], cause: t[1], actions: [t[2] || "See System › Disks and data"] }) : x;
  }
  // Alertes en cours : diagnostics des agents (rapprochés par le coordinateur) de niveau « warning »
  // ou plus ; un diagnostic « info » est un constat, pas une alerte (ni pastille, ni compte).
  function alertes(d) {
    var l = d && d.agents && Array.isArray(d.agents.diagnoses) ? d.agents.diagnoses : [];
    var messages = ((d && d.status || {}).hub_notices || []).filter(function (x) {
      return (x.kind === "message" || x.kind === "advice") && (x.level === "critical" || x.level === "warning");
    }).map(function (x) { return { title: x.message, level: x.level, chains: [x.chain], actions: [], hubNotice: true }; });
    return l.filter(function (x) { return !(x && x.level === "info"); }).map(constat).concat(messages);
  }
  function critique(a) { return a.level === "critical" || a.level === "error"; }
  // liste des alertes lue ou non. Illisible (/api/agents en erreur) : aucune pastille, et un titre
  // qui dit pourquoi ; jamais un faux zéro.
  function alertesConnues(d) { return !!(d && d.agents && Array.isArray(d.agents.diagnoses)); }
  // Pastille de l'onglet « Diagnostics » : même nombre et même couleur que la cloche ; les dessins
  // la montrent sur toutes les pages sauf l'Accueil (accueil-alerte.html, accueil-panne.html : la
  // cloche seule, les alertes étant détaillées dans la page).
  function pastilleOnglet(lg, actif) {
    var d = etat.donnees, al = alertes(d);
    if (actif === "accueil.html" || !alertesConnues(d) || !al.length) { return ""; }
    return remplir(G[lg].pastille_onglet, { N: esc(nombre(al.length, lg)), FOND: al.some(critique) ? "err" : "warn" });
  }

  // ---- balisage
  function onglets(lg, actif, attente) {
    var t = G[lg];
    return '<nav class="' + (attente ? "tabs-attente" : "tabs") + '" aria-label="' + t.onglets_aria + '">' + boutonFonctions(lg, attente) + t.onglets.map(function (o) {
      var on = o[0] === actif;
      return '<a href="' + o[0] + '" class="' + (on ? "on" : "") + '"' + (on ? ' aria-current="page"' : "") + ">" +
        G.icones[o[0]] + "<span>" + o[1] + "</span>" + (o[0] === "diagnostics.html" ? pastilleOnglet(lg, actif) : "") + "</a>";
    }).join("") + "</nav>";
  }
  // Sous-onglets : ceux du dessin ; par récepteur (Réglages, Enregistrements), ceux des vraies
  // chaînes de la Station, avec le libellé réglé.
  function liens(lg, onglet) {
    var s = G[lg].sous[onglet], d = etat.donnees, ch = chaines(d);
    if (!s) { return []; }
    if (onglet === "reglages.html") {
      return physiques(d).map(function (c, k) { return [k ? "reglages-r" + (k + 1) + ".html" : "reglages.html", TXT[lg].recepteur(k + 1, c.label)]; })
        .concat(s.liens.filter(function (l) { return !/^reglages(-r\d)?\.html$/.test(l[0]); }));
    }
    if (onglet === "enregistrements.html") {
      var rang = 0;
      return [s.liens[0]].concat(ch.map(function (c, k) {
        var nom = c.derived ? (lg === "fr" ? "Flux dérivé" : "Derived stream") + " · " + (c.label || c.id) : TXT[lg].recepteur(++rang, "");
        return ["enregistrements-r" + (k + 1) + ".html", nom];
      }));
    }
    return s.liens.filter(function (l) {
      return l[0] !== "systeme-programme.html" && l[0] !== "diagnostics-machine.html";
    });
  }
  function sousOnglets(lg, onglet, actif) {
    var t = G[lg], s = t.sous[onglet];
    if (actif === "systeme-programme.html") actif = "systeme-maj.html";
    if (!s) { return ""; }
    return t.sous_debut + s.aria + '"' + t.sous_style + ">" + liens(lg, onglet).map(function (l) {
      var on = l[0] === actif;
      return '<a href="' + esc(l[0]) + '" class="' + (on ? "on" : "") + '"' + (on ? ' aria-current="page"' : "") + ">" + esc(l[1]) + "</a>";
    }).join("") + "</nav>\n</div>\n";
  }
  // L'index de sortie inclut les enregistrements et les sorties locales. Seul
  // l'identifiant de chaîne relie ce résultat à l'ordre des récepteurs dans Réglages.
  function sortiesRtcm(d) {
    var mesures = d.page && d.page.rtcm, rx = physiques(d);
    if (!mesures || !mesures.known || !Array.isArray(mesures.outputs)) { return []; }
    return mesures.outputs.map(function (s) {
      var r = rx.findIndex(function (p) { return p.id === s.chain; }) + 1;
      var lien = r && Number.isInteger(s.index) && s.index >= 0 ?
        (r === 1 ? "reglages" : "reglages-r" + r) + ".html#messages-" + s.index : "";
      return { titre: (s.mountpoint || "NTRIP") + " · " + (r ? "R" + r : s.chain), lien: lien, types: s.types || [],
        reglages: r ? (r === 1 ? "reglages" : "reglages-r" + r) + ".html" : "",
        position: s.base_position || null, reprise: s.recovery || null };
    });
  }
  function boutonFonctions(lg, attente) {
    return '<button class="fonctions" type="button" aria-haspopup="dialog"' + (attente ? " disabled inert" : "") + ">" +
      (lg === "fr" ? "Fonctions" : "Functions") + '</button>';
  }

  // Réutiliser les noms des onglets et la liste réelle des récepteurs. L'index
  // n'active aucun outil et n'a pas besoin de lire les réglages protégés.
  function fonctions(bouton, lg, d) {
    var fr = lg === "fr", rx = chaines(d), materiel = physiques(d), groupes = [], g = G[lg];
    var synonymes = {
      "etat-liaisons.html": "RTK rovers NTRIP caster",
      "etat-ciel.html": "satellites antenne C/N0 CN0",
      "connexion.html": "connexion login",
      "reglages-station.html": "identité USB notifications courriel webhook Telegram ntfy catalogue IGS",
      "reglages-avance.html": "modèle base voisine horloge réinitialisation",
      "systeme-recepteurs.html": "micrologiciel relais expérimental",
      "systeme-sauvegardes.html": "import export télécharger restaurer fichier de réglages RTKBase settings.conf download restore settings file",
      "systeme-disques.html": "espace disque stockage storage",
      "systeme-maj.html": "logiciel software",
      "systeme-arret.html": "redémarrer reboot restart",
      "diagnostics-reseau.html": "ethernet",
      "etat-journal.html": "historique history",
      "reglages-station.html#ajout-recepteur": "port série serial"
    };
    function groupe(titre, entrees, repere) {
      var liens = entrees.filter(function (l) { return FAITES[l[0].split("#")[0]]; }).map(function (l) {
        var termes = [titre, repere, l[1], l[2], synonymes[l[0]]].join(" ");
        var large = l[1].length > 32 ? ' class="index-long"' : "";
        return '<a href="' + esc(l[0]) + '"' + large + ' data-index="' + esc(cle(termes)) + '">' + esc(l[1]) + '</a>';
      });
      if (liens.length) { groupes.push('<section><h3>' + esc(titre) + '</h3>' + liens.join("") + '</section>'); }
    }
    g.onglets.forEach(function (onglet) {
      var page = onglet[0], items = g.sous[page].liens.filter(function (l) {
        return !/^(?:reglages|enregistrements)-r\d\.html$/.test(l[0]) && l[0] !== "reglages.html";
      });
      items = items.map(function (l) {
        if (l[0] === "systeme-programme.html") return ["systeme-maj.html#programme", l[1]];
        if (l[0] === "diagnostics-machine.html") return ["systeme.html#materiel", l[1]];
        return l;
      });
      if (page === "reglages.html") {
        if (!materiel.length) { items.unshift(["reglages.html", onglet[1]]); }
        if (rx.length < 4) { items.unshift(["reglages-station.html#ajout-recepteur", fr ? "Ajouter un récepteur" : "Add a receiver"]); }
        items.push(["reglages-avance.html#ssr", fr ? "SSR régional" : "Regional SSR"],
          ["reglages-avance.html#secours", fr ? "Secours et complément" : "Fallback and complement"],
          ["reglages-appairage.html#remplacement", fr ? "Relier à un autre hub" : "Pair with another hub"]);
      } else if (page === "diagnostics.html") {
        items.push(["diagnostics.html#conseiller", fr ? "Diagnostic assisté" : "Assisted diagnostics",
          "ia ai cable coaxial antenne antenna signal brouillage interference réseau network"]);
        items.unshift(["diagnostics-acces.html", fr ? "Journal des accès" : "Access log"], ["osnma.html", "Galileo OSNMA"]);
      } else if (page === "enregistrements.html") {
        items.push(["enregistrements.html#depot", fr ? "Dépôt RINEX" : "RINEX upload", "rclone transfert upload"]);
        items.unshift(["enregistrements.html#enr-jours", fr ? "Journées et contrôle RINEX" : "Daily files and RINEX check"]);
      } else if (page === "systeme.html") {
        items.push(["systeme-maj.html#retour-version", fr ? "Comprendre le retour de version" : "How version rollback works", "retour arrière rollback"],
          ["systeme-entretien.html", fr ? "Entretien des récepteurs" : "Receiver maintenance"],
          ["systeme-sauvegardes.html#creer", fr ? "Préparer une sauvegarde" : "Prepare a backup"],
          ["systeme-sauvegardes.html#comparer", fr ? "Comparer et télécharger une copie" : "Compare and download a copy"],
          ["systeme-sauvegardes.html#chiffree", fr ? "Restaurer hors Station" : "Restore off station"],
          ["systeme-disques.html#ssd", fr ? "Enregistrer sur un autre disque (SSD, USB)" : "Record on another disk (SSD, USB)"],
          ["systeme-disques.html#place", fr ? "Faire de la place" : "Free up space"]);
      } else if (page === "accueil.html") {
        items.push(["etat-liaisons.html#echanges", fr ? "Échanges avec le hub" : "Hub exchanges"]);
      }
      groupe(onglet[1], items);
    });
    rx.forEach(function (c, i) {
      var r = "r" + (i + 1), fichiers = "enregistrements-" + r + ".html";
      var items = [
        ["accueil.html#" + r, fr ? "Vue d’ensemble" : "Overview", "accueil home"],
        ["etat-ciel.html#" + r, fr ? "Ciel et signal" : "Sky and signal", synonymes["etat-ciel.html"]],
        ["etat-position.html#" + r, "Position"],
        ["etat-position.html#moyenne-" + r, fr ? "Nouvelle moyenne" : "New average"],
        ["flux-detail.html#" + r, fr ? "Détail du flux" : "Stream details"],
        ["flux-qualite.html#" + r, fr ? "Qualité du signal" : "Signal quality"],
        [fichiers, fr ? "Enregistrements" : "Recordings"],
        [fichiers + "#enr-jours", fr ? "Journées et contrôle RINEX" : "Daily files and RINEX check"]];
      var rang = materiel.indexOf(c) + 1;
      if (!rang) {
        groupe((fr ? "Flux dérivé · " : "Derived stream · ") + (c.label || c.id), items);
        return;
      }
      var cible = "r" + rang, reg = rang === 1 ? "reglages.html" : "reglages-" + cible + ".html";
      items.unshift([reg, fr ? "Réglages" : "Settings", "antenne radôme hauteur centre de phase débit secours"], [reg + "#ajouter", fr ? "Ajouter une sortie" : "Add output", "port série serial TCP NTRIP caster"],
        [reg + "#enregistrement", fr ? "Régler l’enregistrement" : "Recording settings", "RINEX RTCM"]);
      items.push(
        ["systeme-entretien.html#" + cible, fr ? "Entretien" : "Maintenance"],
        ["systeme-entretien.html#micro-" + cible, fr ? "Aperçu du micrologiciel" : "Firmware preview", "micrologiciel firmware logiciel"],
        ["systeme-entretien.html#position-" + cible, fr ? "Aperçu de la mesure de position" : "Position survey preview"],
        ["systeme-entretien.html#ecouter-" + cible, fr ? "Aperçu de l’écoute" : "Listening preview"],
        ["systeme-entretien.html#config-" + cible, fr ? "Aperçu de configuration" : "Configuration preview"]);
      var p = ((d.status && d.status.pipelines) || []).find(function (x) { return x.id === c.id; });
      (p && p.outputs || []).forEach(function (s, index) {
        if (!["ntrip", "ntrip_caster", "tcp_server", "serial"].includes(s.kind)) { return; }
        var nom = s.mountpoint || (s.kind === "ntrip" && String(s.label || "").split("/").pop()) || s.name || (index + 1);
        items.push([reg + "#sortie-" + index, (fr ? "Sortie " : "Output ") + nom + " · R" + rang,
          s.kind === "serial" ? "port série serial" : s.kind === "tcp_server" ? "TCP" : "caster NTRIP"]);
        if (s.kind === "ntrip") {
          items.push([reg + "#messages-" + index, (fr ? "Messages RTCM · " : "RTCM messages · ") + nom + " · R" + rang,
            "caster NTRIP 1005 1006 1033 MSM"]);
        }
      });
      groupe(TXT[lg].recepteur(rang, c.label), items, cible);
    });
    var connecte = d.status && d.status.logged_in;
    groupe(TXT[lg].compte, [["connexion.html", connecte ? TXT[lg].compte : TXT[lg].entrer], connecte ?
      ["systeme.html#mots-de-passe", fr ? "Changer le mot de passe" : "Change password", "system page web station"] :
      ["connexion.html#oubli", fr ? "Mot de passe oublié" : "Forgot password"]]);
    groupe(fr ? "États sans donnée" : "Empty states", g.onglets.map(function (o) {
      return [(o[0] === "accueil.html" ? "etat" : o[0].split(".")[0]) + "-etats-vides.html", o[1]];
    }));
    var dlg = document.createElement("dialog");
    dlg.className = "index-fonctions " + bouton.closest(".app").className;
    dlg.setAttribute("aria-label", bouton.textContent);
    var recherche = fr ? "Rechercher une fonction" : "Find a function";
    var exemple = fr ? "Rechercher (R1, ciel, 1005…)" : "Search (R1, sky, 1005…)";
    dlg.innerHTML = '<div class="index-barre"><input type="search" autofocus placeholder="' + exemple + '" aria-label="' + recherche +
      '"><button type="button">' + TXT[lg].fermer + '</button></div><div class="index-groupes">' + groupes.join("") +
      '</div><p role="status" hidden>' + (fr ? "Aucune fonction trouvée" : "No match") + '</p>';
    var saisir = dlg.querySelector("input");
    // Une recherche par début de mot évite que « ciel » trouve « micrologiciel ».
    function cle(s) { return s.toLowerCase().normalize("NFD").replace(/[\u0300-\u036f]/g, "").replace(/[^\p{L}\p{N}]+/gu, " ").trim(); }
    saisir.addEventListener("input", function () {
      var mots = cle(saisir.value).trim().split(/\s+/);
      dlg.querySelectorAll("section").forEach(function (section) {
        section.querySelectorAll("a").forEach(function (a) {
          var texte = " " + a.dataset.index;
          a.hidden = !mots.every(function (m) { return texte.includes(" " + m); });
        });
        section.hidden = !section.querySelector("a:not([hidden])");
      });
      dlg.querySelector("p").hidden = !!dlg.querySelector("section:not([hidden])");
      dlg.scrollTop = 0;
    });
    dlg.addEventListener("keydown", function (ev) {
      if (ev.key === "Escape") { ev.preventDefault(); dlg.close(); bouton.focus(); }
      if (ev.key === "Enter" && ev.target === saisir && !ev.isComposing && !ev.repeat) {
        var resultats = dlg.querySelectorAll("a:not([hidden])");
        if (resultats.length === 1) { ev.preventDefault(); resultats[0].click(); }
      }
    });
    dlg.addEventListener("click", function (ev) {
      var a = ev.target.closest("a");
      if (a && a.pathname === location.pathname && a.hash && a.hash === location.hash) {
        ev.preventDefault();
        window.dispatchEvent(new Event("hashchange"));
      }
      if (ev.target.closest("button,a")) { dlg.close(); }
    });
    dlg.addEventListener("close", function () { dlg.remove(); });
    document.body.appendChild(dlg);
    dlg.showModal();
  }
  function entete(lg) {
    var t = G[lg], d = etat.donnees || {}, al = alertes(d);
    var nom = d.status && typeof d.status.name === "string" && d.status.name ? d.status.name : "—";
    var code = d.vigie && typeof d.vigie.code === "string" && d.vigie.code ? d.vigie.code : "—";
    var jaune = ((d.status || {}).hub_notices || []).some(function (x) { return x.kind === "update" && x.level === "update"; });
    var pastille = al.length ? remplir(t.pastille, { N: esc(nombre(al.length, lg)), FOND: al.some(critique) ? "err" : "warn" }) : "";
    return remplir(t.entete, { NOM: esc(nom), CODE: esc(code), HEURE: esc(horloge(new Date(), lg)),
      ALERTES_ARIA: esc(alertesConnues(d) ? TXT[lg].alertes(al.length) : TXT[lg].alertesInconnues), PASTILLE: pastille || (jaune ? '<span class="point-maj" aria-hidden="true"></span>' : "") });
  }
  // Zone « dernières valeurs reçues » (dessin accueil-injoignable.html) : pour une page qui n'a pas
  // son propre état injoignable.
  function perime(lg, contenu) {
    var h = heureSeconde(etat.recu || new Date());
    return remplir(G[lg].perime, { ARIA: esc(TXT[lg].perime(h)) }) + "\n" + remplir(G[lg].stalebar, { TEXTE: esc(TXT[lg].stale(h)) }) +
      "\n" + contenu + "\n</div>";
  }

  function blocVisible() {
    var b = document.querySelectorAll("[data-lang]");
    for (var i = 0; i < b.length; i++) { if (!b[i].hidden) { return b[i]; } }
    return null;
  }
  // ---- Configuration refusée ou page ouverte ailleurs (/api/status, « rescue ») : dit en tête de chaque
  // page, avec les copies à remettre pour une personne autorisée.
  var SECOURS = {
    fr: { aria: "Réglages à réparer", bonne: function (q) { return "La Station tourne avec sa dernière configuration bonne, du " + q + ". La diffusion continue."; },
      position: "Attention : la position de l'antenne ne se lit pas dans le fichier refusé. La Station diffuse celle de cette ancienne configuration. Si l'antenne a bougé, réparez les réglages avant de vous servir des corrections.",
      autres: function (q) { return "La Station tourne avec sa dernière configuration bonne, du " + q + ". Les récepteurs qui ne sont pas en quarantaine continuent de diffuser."; },
      aucun: function (q) { return "La Station tourne avec sa dernière configuration bonne, du " + q + ". Aucun récepteur ne diffuse."; }, voir: "Connectez-vous pour voir les positions et confirmer.",
      quarantaine: function (l) { return l.join(", ") + (l.length > 1 ? " sont" : " est") + " en quarantaine : aucune correction ne sort."; }, cause: "Cause : ",
      qPosition: function (m) { return "Le fichier refusé donne une autre position, à " + m + " de celle qui était diffusée."; }, qAntenne: "Le fichier refusé donne une autre antenne ou une autre hauteur d'antenne.",
      qAvant: "Position diffusée avant", qFichier: "Position dans le fichier refusé", qHauteur: "hauteur d'antenne", qSuite: "Sa diffusion reprend quand le fichier est corrigé et accepté. Si l'antenne n'a pas bougé, confirmez l'ancienne position.",
      verifier: "La diffusion reprend avec la position de cette copie : vérifiez que l'antenne y est bien.",
      garder: "Garder l'ancienne position", garderQ: "L'antenne n'a pas bougé ?", garderDetail: function (n) { return n + " diffuse de nouveau avec l'ancienne position, et la Station redémarre. Si l'antenne a bougé, toutes les corrections seront fausses."; }, garderEchec: "La confirmation n'a pas été enregistrée.",
      reparation: "Aucune configuration utilisable. Rien n'est diffusé tant que les réglages ne sont pas réparés.",
      raisons: { syntaxe: "écriture incorrecte", reglage: "réglage inconnu ou valeur inattendue", valeurs: "réglages refusés", illisible: "fichier illisible (droits, lien ou carte abîmée)", absent: "fichier absent" },
      titre: function (f, l) { return f + (l ? ", ligne " + l : ""); },
      faire: "Remettez une copie ci-dessous, ou corrigez le fichier : la Station le relit toutes les 30 secondes. Le fichier refusé est gardé à côté.",
      derniere: "Dernière configuration bonne", copie: "Copie", du: " du ", recepteurs: function (n) { return n + (n > 1 ? " récepteurs" : " récepteur"); },
      remettre: "Remettre", question: "Remettre cette configuration ?", detail: function (q) { return "La configuration du " + q + " remplace le fichier refusé, puis la Station redémarre."; },
      aucune: "Aucune copie utilisable n'est gardée. Corrigez le fichier sur la machine, ou restaurez une sauvegarde.", connexion: "Se connecter pour réparer",
      page: function (a, o, c) { return "La page ne peut pas s'ouvrir sur " + a + " (" + c + "). Elle est ouverte sur " + o + " en attendant et la diffusion continue. Libérez ce port ou changez l'adresse de la page."; },
      causes: { port_pris: "un autre programme utilise déjà ce port", adresse_absente: "cette adresse n'existe pas sur la machine", autre: "raison dans le journal de la Station" },
      echec: "La configuration n'a pas été remise." },
    en: { aria: "Settings to repair", bonne: function (q) { return "The Station is running with its last good configuration, from " + q + ". Broadcasting continues."; },
      position: "Warning: the antenna position cannot be read in the refused file. The Station is broadcasting the one from this previous configuration. If the antenna has moved, repair the settings before using the corrections.",
      autres: function (q) { return "The Station is running with its last good configuration, from " + q + ". Receivers that are not in quarantine keep broadcasting."; },
      aucun: function (q) { return "The Station is running with its last good configuration, from " + q + ". No receiver is broadcasting."; }, voir: "Sign in to see the positions and confirm.",
      quarantaine: function (l) { return l.join(", ") + (l.length > 1 ? " are" : " is") + " in quarantine: no corrections are sent."; }, cause: "Cause: ",
      qPosition: function (m) { return "The refused file gives another position, " + m + " away from the one that was broadcast."; }, qAntenne: "The refused file gives another antenna or another antenna height.",
      qAvant: "Position broadcast before", qFichier: "Position in the refused file", qHauteur: "antenna height", qSuite: "Broadcasting resumes once the file is corrected and accepted. If the antenna has not moved, confirm the previous position.",
      verifier: "Broadcasting resumes with the position in this copy: check that the antenna is really there.",
      garder: "Keep the previous position", garderQ: "The antenna has not moved?", garderDetail: function (n) { return n + " broadcasts again with the previous position, and the Station restarts. If the antenna has moved, all corrections will be wrong."; }, garderEchec: "The confirmation was not saved.",
      reparation: "No usable configuration. Nothing is broadcast until the settings are repaired.",
      raisons: { syntaxe: "incorrect syntax", reglage: "unknown setting or unexpected value", valeurs: "settings refused", illisible: "unreadable file (permissions, link or damaged card)", absent: "missing file" },
      titre: function (f, l) { return f + (l ? ", line " + l : ""); },
      faire: "Put back a copy below, or correct the file: the Station reads it again every 30 seconds. The refused file is kept next to it.",
      derniere: "Last good configuration", copie: "Copy", du: " from ", recepteurs: function (n) { return n + (n === 1 ? " receiver" : " receivers"); },
      remettre: "Put back", question: "Put this configuration back?", detail: function (q) { return "The configuration from " + q + " replaces the refused file, then the Station restarts."; },
      aucune: "No usable copy is kept. Correct the file on the machine, or restore a backup.", connexion: "Sign in to repair",
      page: function (a, o, c) { return "The page cannot open on " + a + " (" + c + "). Meanwhile it is open on " + o + " and broadcasting continues. Free that port or change the page address."; },
      causes: { port_pris: "another program already uses this port", adresse_absente: "this address does not exist on the machine", autre: "reason in the Station log" },
      echec: "The configuration was not put back." }
  };
  function quand(iso, lg) {
    var t = Date.parse(iso);
    return isNaN(t) ? "—" : new Date(t).toLocaleString(lg === "en" ? "en-GB" : "fr-FR", { day: "numeric", month: "long", year: "numeric", hour: "2-digit", minute: "2-digit" });
  }
  // Chaîne qui ne diffuse plus : l'ancienne et la nouvelle position, la raison, et la confirmation de l'ancienne.
  function lieu(o, t, lg) {
    if (!o || typeof o !== "object") { return "—"; }
    var l = Array.isArray(o.llh) ? o.llh : null, x = [];
    if (l) { x.push(nombre(l[0], lg, 8) + "°, " + nombre(l[1], lg, 8) + "°, " + nombre(l[2], lg, 3) + " m"); }
    if (o.antenna) { x.push(o.antenna); }
    if (typeof o.antenna_height_m === "number") { x.push(t.qHauteur + " " + nombre(o.antenna_height_m, lg, 3) + " m"); }
    return x.length ? x.join(" · ") : "—";
  }
  function nomDe(y) {
    var c = chaines(etat.donnees).filter(function (z) { return z.id === y.pipeline; })[0];
    return (c && c.label) || y.pipeline;
  }
  function quarantaine(y, st, t, lg, style, plusieurs) {
    if (!y.old) { return ""; } // lecture protégée : les positions demandent une connexion
    var nom = nomDe(y), m = y.distance_m;
    var ligne = function (q, o) { return '<div><dt style="font-size:13px;color:var(--ink2)">' + esc(q) + '</dt><dd style="margin:0;font-size:14px;line-height:1.55">' + esc(lieu(o, t, lg)) + "</dd></div>"; };
    return '<div data-quarantaine="' + esc(y.pipeline) + '" style="display:flex;flex-direction:column;gap:8px;padding-top:12px;border-top:1px solid color-mix(in srgb,var(--err) 40%,transparent)">' +
      (plusieurs ? '<h3 style="margin:0;font-size:15px">' + esc(nom) + "</h3>" : "") + '<p style="margin:0;font-size:14px;line-height:1.55">' +
      esc(typeof m === "number" && m > 0.01 ? t.qPosition(m < 1000 ? nombre(m, lg, 2) + " m" : nombre(m / 1000, lg, 1) + " km") : t.qAntenne) + "</p>" +
      '<dl style="margin:0;display:flex;flex-direction:column;gap:6px">' + ligne(t.qAvant, y.old) + ligne(t.qFichier, y["new"]) + "</dl>" +
      '<p style="margin:0;font-size:14px;line-height:1.55">' + esc(t.qSuite) + "</p>" + (st.logged_in ? '<div><button type="button" style="' + style + '" data-garder="' + esc(y.pipeline) +
      '" data-nom="' + esc(nom) + '">' + esc(t.garder) + '</button></div><p role="alert" data-garder-echec style="margin:0;font-size:14px" hidden></p>' : "") + "</div>";
  }
  function secours(lg) {
    var st = (etat.donnees && etat.donnees.status) || {}, x = st.rescue, t = SECOURS[lg], h = "";
    if (!x || typeof x !== "object") { return ""; }
    var p = function (s, id) { return '<p style="margin:0;font-size:14px;line-height:1.55"' + (id ? " " + id : "") + ">" + esc(s) + "</p>"; };
    var c = x.config, b = "min-height:44px;padding:0 18px;border-radius:10px;font:600 14px 'IBM Plex Sans',sans-serif;cursor:pointer;background:transparent;color:var(--ink);border:1px solid var(--line)";
    if (c) {
      // Une chaîne en quarantaine passe en titre ; le fichier refusé vient dessous, comme cause.
      var q = Array.isArray(c.quarantine) ? c.quarantine : [], refus = t.titre(c.file || "station.toml", c.line) + (lg === "fr" ? " : " : ": ") +
        (t.raisons[c.reason] || t.raisons.valeurs) + (c.key ? " (" + c.key + ")" : "");
      var toutes = (st.pipelines || []).every(function (z) { return q.some(function (y) { return y.pipeline === z.id; }); });
      h += '<h2 style="margin:0;font-size:17px">' + esc(q.length ? t.quarantaine(q.map(nomDe)) : refus) + "</h2>" + (q.length ? p(t.cause + refus) : "") +
        (c.detail ? p(c.detail) : "") + p(c.mode !== "derniere_bonne" ? t.reparation : (!q.length ? t.bonne : toutes ? t.aucun : t.autres)(quand(c.date_utc, lg))) + (q.length && !st.logged_in ? p(t.voir) : "") +
        q.map(function (y) { return quarantaine(y, st, t, lg, b, q.length > 1); }).join("") + (c.position_unread === true ? p(t.position) : "");
      var l = Array.isArray(c.copies) ? c.copies : [];
      if (!st.logged_in) { h += '<div><a href="' + esc(connexion()) + '">' + esc(t.connexion) + "</a></div>"; }
      else if (!l.length) { h += p(t.aucune); }
      else {
        h += p(t.faire) + '<ul style="list-style:none;margin:0;padding:0;display:flex;flex-direction:column;gap:8px">' + l.map(function (y) {
          var nom = (y.name === "derniere-bonne" ? t.derniere : t.copie) + t.du + quand(y.date_utc, lg);
          return '<li style="display:flex;flex-wrap:wrap;align-items:center;justify-content:space-between;gap:8px 16px"><span>' + esc(nom + " · " + t.recepteurs(y.pipelines)) +
            '</span><button type="button" style="' + b + '" data-remettre="' + esc(y.name) + '" data-date="' + esc(y.date_utc) + '" aria-label="' + esc(t.remettre + " : " + nom) + '">' + esc(t.remettre) + "</button></li>";
        }).join("") + "</ul>" + '<p role="alert" data-remettre-echec style="margin:0;font-size:14px" hidden></p>';
      }
    }
    if (x.page && x.page.open) { h += p(t.page(x.page.asked, x.page.open, t.causes[x.page.cause] || t.causes.autre), "data-page-ailleurs"); }
    return h && '<section data-secours aria-label="' + esc(t.aria) + '" style="display:flex;flex-direction:column;gap:12px;margin-bottom:20px;padding:18px;border-radius:12px;overflow-wrap:anywhere;' +
      'background:color-mix(in srgb,var(--err) 8%,transparent);border:1px solid color-mix(in srgb,var(--err) 40%,transparent)">' + h + "</section>\n";
  }
  function brancherSecours(main, lg) {
    main.querySelectorAll("[data-garder]").forEach(function (b) {
      b.addEventListener("click", function () {
        var t = SECOURS[lg];
        confirmer(main, t.garderQ, t.garderDetail(b.getAttribute("data-nom")), t.garder, function () {
          api("/api/rescue/position", { methode: "POST", corps: { pipeline: b.getAttribute("data-garder") } }).then(function () { charger(); }, function (e) {
            var m = b.parentNode.nextElementSibling;
            if (m) { m.hidden = false; m.textContent = t.garderEchec + (e && e.message ? " " + e.message : ""); }
          });
        });
      });
    });
    main.querySelectorAll("[data-remettre]").forEach(function (b) {
      b.addEventListener("click", function () {
        var t = SECOURS[lg];
        confirmer(main, t.question, t.detail(quand(b.getAttribute("data-date"), lg)) + (main.querySelector("[data-quarantaine]") ? " " + t.verifier : ""), t.remettre, function () {
          api("/api/rescue", { methode: "POST", corps: { copy: b.getAttribute("data-remettre") } }).then(function () { charger(); }, function (e) {
            var m = main.querySelector("[data-remettre-echec]");
            if (m) { m.hidden = false; m.textContent = t.echec + (e && e.message ? " " + e.message : ""); }
          });
        });
      });
    });
  }

  var outils = { esc: esc, nombre: nombre, api: api, langue: langue, horloge: horloge, heureMinute: heureMinute,
    heureSeconde: heureSeconde, adresse: adresse, connexion: connexion, chaines: chaines, alertes: alertes, constat: constat,
    critique: critique, alertesConnues: alertesConnues, muet: function () { return etat.muet; }, relance: relance, recu: function () { return etat.recu; },
    rafraichir: function () { return charger(); }, rendre: function () { rendre(); } };

  // Compteurs lus par les essais (Vigie.rendus) : rendus faits, relectures sans rendu (balisage
  // identique), nœuds remplacés par le dernier rendu et en tout, graphiques gardés pour plus tard.
  var rendus = { faits: 0, sautes: 0, remplaces: 0, total: 0, differes: 0 };
  // Rendu partiel (plainte du propriétaire du 21/12/2026 : la page État se redessinait en entier à
  // chaque relecture) : le balisage neuf est accordé à la page affichée, nœud par nœud ; ce qui n'a pas
  // changé n'est pas touché (défilement, focus, saisie, volets ouverts, survol gardés). Une relecture
  // périodique au même balisage ne touche rien, pas même les branchements. Les graphiques (svg autres
  // que les icônes) ne sont redessinés par les relectures périodiques qu'au plus une fois par minute ;
  // un rendu demandé (clic, choix du récepteur, langue) les redessine tout de suite. Seul le premier
  // rendu, et celui d'un bloc de langue qui devient visible, écrit tout.
  // Rappel de toutes les pages tant qu'aucun mot de passe n'est choisi.
  // Session gardée en mémoire : ouverte ou conservée alors que le disque n'acceptait plus d'écriture.
  function sessionTemporaire(lg) {
    var st = etat.donnees.status || {};
    if (!st.session_temporary) { return ""; }
    var plein = st.session_disk_full !== false;
    var texte = lg === "fr" ? "Le disque " + (plein ? "est" : "était") + " plein. Il faudra vous reconnecter après un redémarrage de la Station." :
      "The disk " + (plein ? "is" : "was") + " full. You will need to sign in again after the Station restarts.";
    var lien = plein ? ' <a href="enregistrements.html#enr-jours">' + esc(lg === "fr" ? "Libérer de la place" : "Free up space") + "</a>" : "";
    return '<p class="session-temporaire" role="status" data-session-temporaire>' + esc(texte) + lien + "</p>\n";
  }
  function sansMotDePasse(lg) {
    if (!(etat.donnees.status || {}).password_missing) { return ""; }
    return '<p class="wrap sans-mdp" role="note">' + esc(TXT[lg].sansMdp) + ' <a href="systeme.html#mots-de-passe">' + esc(TXT[lg].choisirMdp) + "</a></p>\n";
  }
  // Premier mot de passe d'une Station qui a déjà des secrets : `l`, réponse de GET /api/login. Rend null, ou
  // {texte, saisie} : ceux qu'on peut retaper, et s'il y en a.
  function preuves(l, lg) {
    var p = l && Array.isArray(l.setup_proof) ? l.setup_proof : [], x = TXT[lg];
    if (!p.length) { return null; }
    var noms = [];
    p.forEach(function (s) {
      var n = s.typeable && x.preuves[s.kind];
      if (!n) { return; }
      n += s.host ? " " + s.host : "";
      n += s.mountpoint ? " (" + s.mountpoint + ")" : "";
      if (noms.indexOf(n) === -1) { noms.push(n); }
    });
    return { saisie: noms.length > 0, texte: noms.length ? x.preuveX + noms.join(" ; ").replace(/ ; /g, lg === "fr" ? " ; " : "; ") + "." : x.preuveMachine };
  }
  function rendre(periodique) {
    var d = etat.def, lg = langue(), vis = blocVisible();
    if (!d || !vis) { return; }
    if (!etat.donnees) { patienter(); return; }
    var actif = document.activeElement && document.activeElement.id, pareil = false, n0 = rendus.total;
    if (typeof VigieVue !== "undefined") VigieVue.retenir();
    document.querySelectorAll("[data-lang] > .app").forEach(function (app) {
      if (app.parentNode !== vis) { if (app.firstChild) { app.innerHTML = ""; } app.vigieHtml = null; return; }
      var contenu = d.contenu(lg, etat.donnees, outils);
      if (typeof VigieVue !== "undefined") {
        app.classList.add("station");
        contenu = VigieVue.ranger(d.sous, lg, contenu, etat.donnees, etat.muet && !relance());
      }
      // État injoignable : la page le dessine elle-même (accueil), sinon la zone commune.
      if (etat.muet && !d.injoignable) {
        if (!relance()) { contenu = (typeof VigieVue !== "undefined" ? VigieVue.horsLigne(lg) : "") + perime(lg, contenu); }
        else if (!contenu.includes("data-redemarrage")) {
          contenu = '<p role="status" data-redemarrage>' + (lg === "fr" ? "La Station redémarre, environ 10 s." : "The Station is restarting. Allow about 10 seconds.") + "</p>" + contenu;
        }
      }
      var html = entete(lg) + onglets(lg, d.onglet) + G[lg].menu + "\n" + sousOnglets(lg, d.onglet, d.sous) + sansMotDePasse(lg) +
        '<main class="main wrap">\n' + sessionTemporaire(lg) + secours(lg) + contenu + "\n</main>";
      if (periodique === true && app.vigieHtml === html) { pareil = true; return; }
      accord.periodique = periodique === true; accord.differe = false; accord.grapheFait = false;
      accord.graphes = !accord.periodique || Date.now() - grapheLe >= GRAPHE_MS;
      if (app.firstChild && app.querySelector(":scope > header")) {
        remplacer(app, html);
        if (!accord.periodique) { remettreChoix(app); }
      } else { app.innerHTML = html; accord.grapheFait = true; }
      if (accord.grapheFait) { grapheLe = Date.now(); }
      // Graphique gardé pour plus tard : la relecture suivante refera la comparaison.
      app.vigieHtml = accord.differe ? null : html;
      if (accord.differe) { rendus.differes++; }
    });
    if (pareil) { rendus.sautes++; return; }
    rendus.faits++;
    rendus.remplaces = rendus.total - n0;
    document.title = ((etat.donnees && etat.donnees.status && etat.donnees.status.name) || "RTKC Station") + " — " + (d.titre[lg] || d.titre.fr);
    // Branchements sur une page gardée d'un rendu à l'autre : ceux du rendu précédent sont retirés
    // avant les nouveaux, comme si la page était neuve (sinon un bouton gardé aurait deux écouteurs).
    brancherTout(vis, function () {
      brancher(vis, lg);
      brancherSecours(vis.querySelector("main"), lg);
      if (typeof VigieVue !== "undefined") VigieVue.brancher(vis.querySelector("main"), outils);
      if (d.brancher && etat.donnees) { d.brancher(vis.querySelector("main"), etat.donnees, outils); }
    });
    var el = actif && vis.querySelector("#" + CSS.escape(actif));
    // Une arrivée sur un raccourci a pu déplacer volontairement le focus.
    if (el && document.activeElement === document.body) { el.focus({ preventScroll: true }); }
    document.dispatchEvent(new CustomEvent("vigie:rendu"));
  }

  var ECOUTES = [];
  function brancherTout(vis, faire) {
    ECOUTES.forEach(function (e) { e[0].removeEventListener(e[1], e[2], e[3]); });
    ECOUTES = [];
    var proto = EventTarget.prototype, orig = proto.addEventListener;
    // Seuls les éléments de la page affichée hors fenêtres de dialogue sont suivis : une fenêtre ouverte
    // par un bouton garde ses écouteurs (elle se ferme elle-même).
    proto.addEventListener = function (type, f, o) {
      if (this && this.nodeType === 1 && vis.contains(this) && !this.closest("dialog, [role=dialog], [role=alertdialog]")) { ECOUTES.push([this, type, f, o]); }
      return orig.call(this, type, f, o);
    };
    try { faire(); } finally { proto.addEventListener = orig; }
  }

  // ---- Remplacement partiel : l'arbre affiché est accordé au nouveau balisage, nœud par nœud ; un nœud
  // égal est gardé tel quel, un nœud d'un autre genre est remplacé ; quand le nombre d'enfants change,
  // les enfants du même genre au début et à la fin sont accordés un à un et seul le milieu est remplacé.
  var GRAPHE_MS = 60000, grapheLe = 0, accord = { periodique: false, differe: false, graphes: true, grapheFait: false };
  function remplacer(vieux, html) {
    var t = document.createElement("template"), reste = [], foc = document.activeElement;
    t.innerHTML = html;
    // Ce qui est posé après <main> par la page (fenêtre ouverte, panneau du compte) est gardé.
    while (vieux.childNodes.length > t.content.childNodes.length && vieux.lastChild && vieux.lastChild.nodeType === 1 && vieux.lastChild.nodeName !== "MAIN") {
      reste.unshift(vieux.removeChild(vieux.lastChild));
    }
    accorder(vieux, t.content);
    reste.forEach(function (x) { vieux.appendChild(x); });
    if (foc && foc !== document.activeElement && vieux.contains(foc)) { foc.focus({ preventScroll: true }); }
  }
  function taille(n) { return n.nodeType === 1 ? 1 + n.getElementsByTagName("*").length : 0; }
  // Graphique : un dessin svg qui n'est pas une icône (les icônes des dessins ont une vue 0 0 24 24).
  function graphique(n) { return n.nodeName === "svg" && n.getAttribute("viewBox") !== "0 0 24 24"; }
  function contientGraphique(n) {
    if (n.nodeType !== 1) { return false; }
    if (graphique(n)) { return true; }
    var l = n.getElementsByTagName("svg");
    for (var i = 0; i < l.length; i++) { if (graphique(l[i])) { return true; } }
    return false;
  }
  function mettre(a, y, x) {
    if (contientGraphique(y) || (x && contientGraphique(x))) { accord.grapheFait = true; }
    if (x) { rendus.total += taille(x); a.replaceChild(y, x); } else { a.appendChild(y); }
  }
  function accorder(a, b) {
    var an = Array.prototype.slice.call(a.childNodes), bn = Array.prototype.slice.call(b.childNodes), i;
    if (an.length === bn.length) {
      for (i = 0; i < an.length; i++) { accorderNoeud(a, an[i], bn[i]); }
      return;
    }
    var genre = function (x, y) { return x.nodeType === y.nodeType && x.nodeName === y.nodeName && (x.nodeType !== 1 || x.id === y.id); };
    var d0 = 0, f0 = 0;
    while (d0 < an.length && d0 < bn.length && genre(an[d0], bn[d0])) { d0++; }
    while (f0 < an.length - d0 && f0 < bn.length - d0 && genre(an[an.length - 1 - f0], bn[bn.length - 1 - f0])) { f0++; }
    var apres = f0 ? an[an.length - f0] : null;
    for (i = d0; i < an.length - f0; i++) {
      if (contientGraphique(an[i])) { accord.grapheFait = true; }
      rendus.total += taille(an[i]); a.removeChild(an[i]);
    }
    for (i = d0; i < bn.length - f0; i++) { if (contientGraphique(bn[i])) { accord.grapheFait = true; } a.insertBefore(bn[i], apres); }
    for (i = 0; i < d0; i++) { accorderNoeud(a, an[i], bn[i]); }
    for (i = 1; i <= f0; i++) { accorderNoeud(a, an[an.length - i], bn[bn.length - i]); }
  }
  function accorderNoeud(a, x, y) {
    if (x.isEqualNode(y)) { return; }
    if (x.nodeType !== y.nodeType || x.nodeName !== y.nodeName) { mettre(a, y, x); return; }
    if (x.nodeType !== 1) { if (x.nodeValue !== y.nodeValue) { x.nodeValue = y.nodeValue; } return; }
    // Graphique changé : redessiné sur place (seuls ses éléments changés le sont), mais par une relecture
    // périodique au plus une fois par minute ; sinon gardé tel quel jusqu'à la prochaine fois.
    if (graphique(x) && graphique(y)) {
      if (!accord.graphes) { accord.differe = true; return; }
      accord.grapheFait = true;
    }
    accorderAttributs(x, y);
    // Relecture périodique : la saisie, les cases et les listes restent ce que la personne en a fait
    // (le balisage ne change que leur valeur d'origine). Rendu demandé : elles reprennent le balisage,
    // sauf le champ où l'on écrit.
    if (!accord.periodique && x.nodeName === "INPUT" && x.type !== "checkbox" && x.type !== "radio" && x !== document.activeElement &&
      x.value !== (y.getAttribute("value") || "")) { x.value = y.getAttribute("value") || ""; }
    accorder(x, y);
    if (!accord.periodique && x.nodeName === "TEXTAREA" && x !== document.activeElement && x.value !== x.defaultValue) { x.value = x.defaultValue; }
  }
  // Rendu demandé (clic, refus, enregistrement) : les cases, boutons radio et listes gardés reprennent le
  // choix écrit par la page (un choix refusé revient) ; le texte tapé, lui, reste.
  function remettreChoix(app) {
    app.querySelectorAll("main input[type=checkbox], main input[type=radio]").forEach(function (x) {
      var c = x.hasAttribute("checked");
      if (x.checked !== c) { x.checked = c; }
    });
    app.querySelectorAll("main select").forEach(function (x) {
      var k = 0, j;
      for (j = 0; j < x.options.length; j++) { if (x.options[j].hasAttribute("selected")) { k = j; } }
      if (x.selectedIndex !== k) { x.selectedIndex = k; }
    });
  }
  // Attributs : ceux du balisage ; un volet garde son état ouvert ou fermé (choix de la personne).
  function accorderAttributs(x, y) {
    var j;
    for (j = x.attributes.length - 1; j >= 0; j--) {
      var nom = x.attributes[j].name;
      if (!y.hasAttribute(nom) && !(nom === "open" && x.nodeName === "DETAILS")) { x.removeAttribute(nom); }
    }
    for (j = 0; j < y.attributes.length; j++) {
      var at = y.attributes[j];
      if (at.name === "open" && x.nodeName === "DETAILS") { continue; }
      if (x.getAttribute(at.name) !== at.value) { if (at.namespaceURI) { x.setAttributeNS(at.namespaceURI, at.name, at.value); } else { x.setAttribute(at.name, at.value); } }
    }
  }

  // Bouton des alertes, compte.
  function brancher(vis, lg) {
    var index = vis.querySelector(".fonctions");
    if (index) { index.addEventListener("click", function () { fonctions(index, lg, etat.donnees || {}); }); }
    var boutons = vis.querySelectorAll(".bar > div:last-child > button");
    if (boutons[1]) { boutons[1].addEventListener("click", function () { location.assign("diagnostics.html"); }); }
    // alertes inconnues, la cloche et l'onglet disent pourquoi.
    if (etat.donnees && !alertesConnues(etat.donnees)) {
      if (boutons[1]) { boutons[1].title = TXT[lg].alertesPourquoi; }
      var od = vis.querySelector('.tabs a[href="diagnostics.html"]');
      if (od) { od.title = TXT[lg].alertesPourquoi; }
    }
    if (boutons[2]) {
      boutons[2].setAttribute("aria-expanded", "false");
      boutons[2].addEventListener("click", function (ev) { ev.stopPropagation(); compte(boutons[2], lg); });
    }
  }

  // Panneau du compte (sans dessin : fait avec le panneau « Affichage ») : la Station a un seul mot
  // de passe ; écrit seulement quand il est ouvert.
  function compte(bouton, lg) {
    var vieux = document.getElementById("compte-panneau");
    if (vieux) { vieux.parentNode.remove(); bouton.setAttribute("aria-expanded", "false"); return; }
    var x = TXT[lg], st = etat.donnees && etat.donnees.status, dedans = !!(st && st.logged_in && (st.has_session !== false || st.password_missing || !st.login_configured));
    var b = "display:inline-flex;align-items:center;justify-content:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;" +
      "font:600 14px 'IBM Plex Sans',sans-serif;cursor:pointer;background:transparent;color:var(--ink);border:1px solid var(--line)";
    var div = document.createElement("div");
    div.innerHTML = '<div id="compte-panneau" class="menu" role="dialog" aria-label="' + x.compte + '">' +
      '<div style="display:flex;align-items:center;justify-content:space-between;gap:12px"><span style="font-family:\'Bricolage Grotesque\',\'IBM Plex Sans\',sans-serif;font-size:17px;font-weight:600">' +
      x.compte + '</span><button type="button" class="x" aria-label="' + x.fermer + '">' +
      '<svg aria-hidden="true" width="18" height="18" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" style="flex:none"><path d="M6 6l12 12M18 6 6 18"/></svg></button></div>' +
      '<p style="margin:0;font-size:13px;color:var(--mut)">' + (dedans ? x.connecte : x.pasConnecte) + "</p>" +
      (dedans && st.has_session === false ? "" : dedans ? '<button type="button" data-sortir style="' + b + '">' + x.sortir + "</button>"
        : '<a href="' + esc(connexion()) + '" style="' + b + ';text-decoration:none">' + x.entrer + "</a>") + "</div>";
    bouton.closest("header").appendChild(div);
    bouton.setAttribute("aria-expanded", "true");
    var fermer = function () { div.remove(); bouton.setAttribute("aria-expanded", "false"); bouton.focus(); document.removeEventListener("keydown", echap); };
    var echap = function (ev) { if (ev.key === "Escape") { fermer(); } };
    document.addEventListener("keydown", echap);
    div.querySelector(".x").addEventListener("click", fermer);
    var sortir = div.querySelector("[data-sortir]");
    if (sortir) {
      sortir.addEventListener("click", function () {
        fetch("/api/logout", { method: "POST", credentials: "same-origin", headers: { "content-type": "application/json" }, body: "{}" })
          .then(function () { return fetch("/api/status", { credentials: "same-origin", cache: "no-store" }); })
          // Lecture protégée : rien de ce qui était affiché ne reste à l'écran.
          .then(function (r) { if (r.status === 401) { location.reload(); } else { charger(); } }, function () { charger(); });
        fermer();
      });
    }
    (div.querySelector("a,[data-sortir]") || div.querySelector(".x")).focus();
  }

  // Le dialogue natif garde le focus. Échap, Annuler ou une vue remplacée
  // ne doivent jamais valider l'action, ni recharger le formulaire.
  function confirmer(main, titre, texte, oui, suite) {
    var dlg = document.createElement("dialog");
    dlg.className = "voile";
    dlg.setAttribute("aria-labelledby", "confirmation-titre");
    dlg.setAttribute("aria-describedby", "confirmation-detail");
    dlg.innerHTML = '<form method="dialog" class="dlg"><h2 id="confirmation-titre">' + esc(titre) +
      '</h2><p id="confirmation-detail">' + esc(texte) + '</p><div class="pied">' +
      '<button data-non autofocus value="non">' + (langue() === "fr" ? "Annuler" : "Cancel") +
      '</button><button data-oui value="oui">' + esc(oui) + "</button></div></form>";
    main.closest(".app").appendChild(dlg);
    dlg.addEventListener("close", function () {
      var valide = dlg.returnValue === "oui" && dlg.isConnected && main.isConnected && !main.closest("[hidden]");
      dlg.remove();
      if (valide) { suite(); }
    }, { once: true });
    dlg.showModal();
  }

  // ---- données et relectures
  function occupe() {
    var m = blocVisible();
    if (!m) { return false; }
    var d = m.querySelectorAll("dialog[open], [role=dialog], [role=alertdialog]");
    for (var i = 0; i < d.length; i++) { if (!d[i].closest("[hidden]") && d[i].getClientRects().length > 0) { return true; } }
    var a = document.activeElement;
    if (a && m.contains(a) && a.tagName === "SELECT") {
      // Un choix terminé garde le focus. Seule la liste dépliée retient le rendu.
      try { return a.matches(":open"); } catch (_) {
        if (a.vigieChoix === undefined) {
          var agir = function () { a.vigieChoix = Date.now(); };
          agir();
          ["pointerdown", "keydown", "input", "focus"].forEach(function (type) { a.addEventListener(type, agir); });
        }
        return Date.now() - a.vigieChoix < 30000;
      }
    }
    return !!(a && m.contains(a) && /^(INPUT|TEXTAREA)$/.test(a.tagName) && a.type !== "radio" && a.type !== "checkbox");
  }
  function relireCloche() {
    var m = blocVisible(), lg = langue(), sel = ".bar > div:last-child > button";
    var bouton = m && m.querySelectorAll(sel)[1];
    if (!bouton) { return; }
    var tmp = document.createElement("template");
    tmp.innerHTML = entete(lg);
    var futur = tmp.content.querySelectorAll(sel)[1];
    if (!futur) { return; }
    bouton.innerHTML = futur.innerHTML;
    bouton.setAttribute("aria-label", futur.getAttribute("aria-label"));
    if (alertesConnues(etat.donnees)) { bouton.removeAttribute("title"); }
    else { bouton.title = TXT[lg].alertesPourquoi; }
    var app = bouton.closest(".app");
    if (app) { app.vigieHtml = null; }
  }
  // Les six liens fixes fonctionnent avant la première réponse. Aucun compte, nom,
  // récepteur ou état supposé. L'index attend la liste des récepteurs et des sorties.
  // Le premier rendu complète ce même en-tête pour garder les liens et le focus.
  function patienter() {
    var vis = blocVisible(), lg = langue(), app = vis && vis.querySelector(":scope > .app");
    if (!app) { return; }
    var msg = app.querySelector(".bar[role=status]");
    if (!msg) {
      document.querySelectorAll("[data-lang][hidden] > .app").forEach(function (autre) { autre.replaceChildren(); });
      app.innerHTML = '<header class="top"><div class="wrap"><div class="bar" role="status"></div>\n' +
        onglets(lg, etat.def.onglet, true) + "</div></header>";
      msg = app.querySelector(".bar[role=status]");
    }
    msg.textContent = etat.muet ? (lg === "fr" ? "Station injoignable. Nouvel essai…" : "Station unreachable. Retrying…") :
      (lg === "fr" ? "RTKC Station · Chargement…" : "RTKC Station · Loading…");
  }

  // Relecture périodique (minuterie) ou demandée (premier chargement, bouton, page) ; onglet caché :
  // aucune relecture périodique, elle repart quand l'onglet revient.
  function relire() { return charger(true); }
  function charger(periodique) {
    clearTimeout(etat.minuterie);
    var d = etat.def;
    if (periodique === true && document.hidden && etat.donnees) { etat.enAttente = true; return Promise.resolve(); }
    etat.enAttente = false;
    // Partager les lectures d’identité et d’état avec la page pour ce tour uniquement.
    var debut = Date.now(), reprise = etat.redemarrage;
    var statut = lire("/api/status"), identite = lire("/api/vigie");
    return Promise.all([statut, identite, lire("/api/agents"), d.charger(api, outils, identite, statut)])
      .then(function (r) {
        etat.donnees = { status: r[0], vigie: r[1], agents: r[2], page: r[3] };
        // Une lecture déjà en vol au clic ne vaut pas confirmation de reprise.
        if (reprise && reprise === etat.redemarrage && (reprise.coupure || debut >= reprise.apres)) etat.redemarrage = null;
        etat.recu = new Date(); etat.muet = false;
        if (occupe()) { relireCloche(); etat.minuterie = setTimeout(relire, Math.min(d.intervalle || 5000, 5000)); return; }
        rendre(periodique === true);
        if (d.intervalle) { etat.minuterie = setTimeout(relire, d.intervalle); }
      }, function (e) {
        if (!(e instanceof Muet)) { throw e; }
        if (relance()) etat.redemarrage.coupure = true;
        etat.muet = true;
        rendre(periodique === true);
        etat.minuterie = setTimeout(relire, RELANCE_MS);
      });
  }

  function page(def) {
    etat.def = def;
    charger();
    patienter();
    var dernier = null;
    var obs = new MutationObserver(function () { var v = blocVisible(); if (v !== dernier) { dernier = v; rendre(); } });
    document.querySelectorAll("[data-lang]").forEach(function (b) { obs.observe(b, { attributes: true, attributeFilter: ["hidden"] }); });
    dernier = blocVisible();
    document.addEventListener("visibilitychange", function () {
      if (!document.hidden && etat.enAttente) { etat.enAttente = false; relire(); }
    });
    setInterval(function () {
      var c = document.querySelector("[data-lang]:not([hidden]) .clock");
      if (c && c.lastChild && c.lastChild.nodeType === 3) { c.lastChild.nodeValue = horloge(new Date(), langue()); }
    }, 15000);
    document.addEventListener("click", function (ev) {
      var p = document.getElementById("compte-panneau");
      if (p && !p.contains(ev.target)) { p.parentNode.remove(); }
    });
  }

  return { page: page, api: api, session: session, preuves: preuves, preuveLibelle: function (lg) { return TXT[lg].preuveL; }, lireMotsDePasse: lireMotsDePasse, esc: esc, confirmer: confirmer, nombre: nombre, sortiesRtcm: sortiesRtcm, boutonFonctions: boutonFonctions, fonctions: fonctions,
    Muet: Muet, occupe: occupe, rendus: rendus, faite: function (n) { return !!FAITES[n]; } };
})();

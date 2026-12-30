// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Réglages », sous-onglet « Station ». Design : dessin
// reglages-station.html (générateur subpages.py, reglages_station). Données : /api/settings (nom,
// sous-titre, alertes envoyées, liaisons au hub, appareils, copies de station.toml),
// /api/vigie/settings (code court, commune, pays : réglages propres au C, vigie.json),
// /api/vigie/reglages (clé de la liaison au hub), /api/antennes (liste des
// antennes de l'IGS). Identité et alertes : un bouton « Enregistrer » (absent du dessin), rien ne part
// avant ; les deux cartes d'alertes partent ensemble. Le nom et le sous-titre, comme les alertes, sont dans
// station.toml, que la Station ne lit qu'à son démarrage : elle redémarre (code 76, 2 s) et la diffusion
// s'interrompt ; code court, commune et pays sont dans vigie.json (sans redémarrage). Partie ajoutée
// (fonctions de l'ancien écran) : récepteurs et ajout d'un récepteur, appareils branchés, liste des
// antennes de l'IGS, autres canaux d'alerte, lecture protégée, copies de station.toml et retour à une copie.
/* global VigieVue, Vigie, VR */
(function () {
  "use strict";
  var esc = VR.esc;
  var PAYS = ["France", "Belgique", "Suisse", "Luxembourg", "Canada", "Monaco"];
  var BAUDS = [9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600];
  var T = {
    fr: {
      h1: "Réglages de la station", sous: "Ce qui vaut pour toute la station, quel que soit le récepteur.",
      relie: function (n) { return n > 1 ? n + " récepteurs reliés au hub" : "Relié au hub"; }, nonRelie: "Pas relié au hub",
      identite: "Identité", nom: "Nom de la station", code: "Code court", commune: "Commune", pays: "Pays", autrePays: "autre (à écrire ci-dessous)",
      titre: "Titre en haut des pages", titreHint: "Sous-titre affiché sous le nom de la station. Vide : le texte par défaut.",
      codeHint: function (s) { return s === "point_de_montage" ? "Vide : le premier point de montage, affiché en ce moment." : "4 à 9 lettres ou chiffres."; },
      enregistrer: "Enregistrer", rien: "Rien à enregistrer : aucun changement, la station n'est pas redémarrée.", nomVide: "Le nom de la station ne peut pas être vide.",
      redemarre: "Enregistrer redémarre la station : la diffusion de tous ses récepteurs s'interrompt quelques secondes.",
      redemarreNom: "Changer le nom ou le titre redémarre la station : la diffusion de tous ses récepteurs s'interrompt quelques secondes. Le code court, la commune et le pays s'enregistrent sans redémarrage.",
      ensemble: "Les cartes « Alertes envoyées » et « Autres canaux d'alerte » s'enregistrent ensemble, par l'un ou l'autre bouton.",
      aucunCanal: "Indiquez au moins un canal. Pour ne plus rien envoyer : « Retirer toutes les alertes », plus bas.",
      silenceFaux: "Le silence entre deux envois est un nombre entier de secondes. Rien n'a été envoyé.", essaiAvant: "Enregistrez d'abord les alertes : l'essai utilise les réglages enregistrés.",
      hub: "Hub", hubRelie: "relié", hubNon: "non relié", adresseHub: "Adresse du hub", aucunHub: "aucun",
      idStation: "Identifiant de la station", idHint: "Choisi par le hub à l'appairage ; la station ne garde que sa clé.", idInconnu: "inconnu",
      cle: "Clé de la station", cleHint: "Donnée par le hub à l'inscription. Jamais affichée en clair.", cleAucune: "aucune",
      appairage: "Appairage des récepteurs",
      alertes: "Alertes envoyées", ntfy: "ntfy : URL du sujet", courriel: "Courriel : destinataire(s)", niveau: "Niveau envoyé",
      nTout: "Tout", nAlertes: "Alertes et pannes", nPannes: "Pannes seulement", silence: "Silence entre deux envois d'une même alerte (s)",
      essai: "Envoyer une alerte d’essai", essaiOk: "Alerte d'essai envoyée.", essaiNon: function (e) { return "Alerte d'essai non envoyée : " + e; },
      acces: "Lecture des pages",
      suspendu: "suspendu",
      // partie ajoutée
      plus: "Autres réglages de la station",
      rx: "Récepteurs", rxMeta: function (n, m) { return n + " sur " + m + " au plus"; }, ouvrir: "Régler",
      rxAjout: "Ajouter un récepteur", port: "Port série", tcp: "— adresse TCP ci-contre —", vitesse: "Vitesse (bauds)", adresse: "Ou adresse TCP",
      ident: "Identifiant du récepteur (libre)", sid: "Identifiant de station RTCM (0 à 4095)", antenne: "Antenne (code IGS)",
      rxNote: "Le récepteur est lu tel quel (rien ne lui est envoyé) ; ses casters s'ajoutent ensuite sur sa page.",
      rxLimite: function (n) { return "La limite de " + n + " récepteurs est atteinte."; },
      rxAjouter: "Ajouter le récepteur", auto: "Le premier récepteur est détecté automatiquement sur une Station neuve. Ajoutez les suivants ici.",
      app: "Appareils branchés", appMeta: function (n, m) { return n + " appareil(s)" + (m ? " · " + m + " absent(s)" : ""); },
      appAucun: "Aucun appareil série USB branché.", appUtilise: function (w) { return "récepteur " + w; }, appLibre: "libre", appAbsent: "débranché : il reprend seul dès qu'il est rebranché",
      igs: "Liste des antennes de l'IGS", igsTel: "Autoriser le téléchargement de la liste (igs20.atx)", igsNote: function (v) { return v.fichier ? "Liste " + (v.fichier.edition || "") + " téléchargée le " + new Date(v.fichier.telecharge_le).toLocaleString("fr-FR") + " depuis " + v.adresse + "." : "Liste non téléchargée : aucun contact extérieur tant que le téléchargement est éteint. Source : " + (v.source || "IGS") + "."; },
      igsAdresse: "Adresse du fichier", igsMaj: "Télécharger maintenant", igsEnr: "Enregistrer", igsErr: function (e) { return "Dernier essai : " + e; },
      canaux: "Autres canaux d'alerte", ntfyTok: "Jeton ntfy (facultatif)", webhook: "Webhook (POST JSON)", webhookTok: "Jeton du webhook (facultatif)",
      tgId: "Telegram : identifiant de la conversation", tgTok: "Jeton du robot Telegram", smtp: "Serveur SMTP", smtpUser: "Compte SMTP", smtpMdp: "Mot de passe SMTP",
      exp: "Expéditeur (facultatif)", resolu: "Prévenir aussi quand c'est résolu", garde: "inchangé si vide", canauxEnr: "Enregistrer les alertes", canauxRetirer: "Retirer toutes les alertes",
      canauxNote: "Au moins un canal. Les jetons et le mot de passe SMTP vont dans secrets/ (0600), jamais dans station.toml.",
      lectureQ: "Ouvrir la lecture au réseau local ?", lectureOui: "Autoriser la lecture",
      lecture: "Lecture des pages réservée aux personnes connectées",
      lectureAvant: "Choisissez d’abord un mot de passe dans Système › Machine.",
      lectureTxt: "Une fois le mot de passe choisi, le réseau local peut encore regarder les pages, sans les mots de passe ni les adresses privées ; tout changement demande de se connecter. Avant tout accès par Docker ou un relais qui masque l’adresse du visiteur, exigez aussi le mot de passe en local dans Système › Machine.",
      copies: "Copies de station.toml", copiesMeta: function (n) { return n + " copie(s)"; }, comparer: "Comparer", revenir: "Revenir à cette copie", aucuneCopie: "Aucune copie : chaque changement en garde une.",
      diff: function (n) { return "Différences avec « " + n + " » (− dans la copie, + aujourd'hui) :"; }, confirmer: function (x) { return "Confirmer : " + x + " ?"; }
    },
    en: {
      h1: "Station settings", sous: "What applies to the whole station, whatever the receiver.",
      relie: function (n) { return n > 1 ? n + " receivers linked to the hub" : "Linked to the hub"; }, nonRelie: "Not linked to the hub",
      identite: "Identity", nom: "Station name", code: "Short code", commune: "Town", pays: "Country", autrePays: "other (type it below)",
      titre: "Title at the top of pages", titreHint: "Subtitle shown under the station name. Empty: the default text.",
      codeHint: function (s) { return s === "point_de_montage" ? "Empty: the first mountpoint, shown now." : "4 to 9 letters or digits."; },
      enregistrer: "Save", rien: "Nothing to save: no change, the station is not restarted.", nomVide: "The station name cannot be empty.",
      redemarre: "Saving restarts the station: broadcasting from all its receivers stops for a few seconds.",
      redemarreNom: "Changing the name or the title restarts the station: broadcasting from all its receivers stops for a few seconds. The short code, town and country are saved without a restart.",
      ensemble: "The “Alerts sent” and “Other alert channels” cards are saved together, with either button.",
      aucunCanal: "Enter at least one channel. To stop all sending: “Remove all alerts”, further down.",
      silenceFaux: "The silence between two sends is a whole number of seconds. Nothing was sent.", essaiAvant: "Save the alerts first: the test uses the saved settings.",
      hub: "Hub", hubRelie: "linked", hubNon: "not linked", adresseHub: "Hub address", aucunHub: "none",
      idStation: "Station ID", idHint: "Chosen by the hub when pairing; the station only keeps its key.", idInconnu: "unknown",
      cle: "Station key", cleHint: "Given by the hub at registration. Never shown in clear.", cleAucune: "none",
      appairage: "Receiver pairing",
      alertes: "Alerts sent", ntfy: "ntfy: topic URL", courriel: "Email: recipient(s)", niveau: "Level sent",
      nTout: "Everything", nAlertes: "Alerts and failures", nPannes: "Failures only", silence: "Silence between two sends of the same alert (s)",
      essai: "Send a test alert", essaiOk: "Test alert sent.", essaiNon: function (e) { return "Test alert not sent: " + e; },
      acces: "Reading the pages",
      suspendu: "suspended",
      plus: "Other station settings",
      rx: "Receivers", rxMeta: function (n, m) { return n + " of " + m + " at most"; }, ouvrir: "Settings",
      rxAjout: "Add a receiver", port: "Serial port", tcp: "— TCP address alongside —", vitesse: "Speed (baud)", adresse: "Or TCP address",
      ident: "Receiver ID (free)", sid: "RTCM station ID (0 to 4095)", antenne: "Antenna (IGS code)",
      rxNote: "The receiver is read as is (nothing is sent to it); its casters are added on its own page.",
      rxLimite: function (n) { return "The limit of " + n + " receivers has been reached."; },
      rxAjouter: "Add the receiver", auto: "A new Station detects the first receiver automatically. Add further receivers here.",
      app: "Plugged-in devices", appMeta: function (n, m) { return n + " device(s)" + (m ? " · " + m + " missing" : ""); },
      appAucun: "No USB serial device plugged in.", appUtilise: function (w) { return "receiver " + w; }, appLibre: "free", appAbsent: "unplugged: it resumes by itself once plugged back",
      igs: "IGS antenna list", igsTel: "Allow downloading the list (igs20.atx)", igsNote: function (v) { return v.fichier ? "List " + (v.fichier.edition || "") + " downloaded on " + new Date(v.fichier.telecharge_le).toLocaleString("en-GB") + " from " + v.adresse + "." : "List not downloaded: no outside contact while the download is off. Source: " + (v.source || "IGS") + "."; },
      igsAdresse: "File address", igsMaj: "Download now", igsEnr: "Save", igsErr: function (e) { return "Last attempt: " + e; },
      canaux: "Other alert channels", ntfyTok: "ntfy token (optional)", webhook: "Webhook (POST JSON)", webhookTok: "Webhook token (optional)",
      tgId: "Telegram: chat ID", tgTok: "Telegram bot token", smtp: "SMTP server", smtpUser: "SMTP account", smtpMdp: "SMTP password",
      exp: "Sender (optional)", resolu: "Also notify when resolved", garde: "unchanged if empty", canauxEnr: "Save alerts", canauxRetirer: "Remove all alerts",
      canauxNote: "At least one channel. Tokens and the SMTP password go to secrets/ (0600), never into station.toml.",
      lectureQ: "Allow the local network to read these pages?", lectureOui: "Allow access",
      lecture: "Pages readable by signed-in people only",
      lectureAvant: "Choose a password first in System › Machine.",
      lectureTxt: "Once a password is chosen, the local network can still view the pages, without passwords or private addresses; any change requires signing in. Before allowing access through Docker or a proxy that hides the visitor’s address, also require a local password in System › Machine.",
      copies: "Copies of station.toml", copiesMeta: function (n) { return n + " cop(ies)"; }, comparer: "Compare", revenir: "Go back to this copy", aucuneCopie: "No copy: each change keeps one.",
      diff: function (n) { return "Differences with “" + n + "” (− in the copy, + today):"; }, confirmer: function (x) { return "Confirm: " + x + "?"; }
    }
  };
  var diffAffiche = null; // {name, lines}
  var envoi = false; // un enregistrement en cours : les boutons attendent sa réponse
  // Champs touchés de la carte « Autres canaux », gardés d'un rendu à l'autre jusqu'à l'envoi accepté ;
  // les jetons et le mot de passe restent des propriétés des champs, jamais des attributs du balisage.
  var saisieCanaux = {};

  // Adresse ou identifiant masqué sans session : champ vide, dont l'indication dit qu'il est gardé.
  function masque(c, k, t) { return c[k + "_masked"] ? ' placeholder="' + esc(t.garde) + '"' : ""; }
  var MASQUES = ["ntfy", "webhook", "telegram_chat_id", "email_to", "email_user", "email_from"];
  var touches = {}; // champs masqués de la carte « Alertes » modifiés, même pour les vider
  function canaux(d) { return (d.page.set.notify && d.page.set.notify.channels) || {}; }
  function liaisons(d) { return (d.page.rg && d.page.rg.pairing && d.page.rg.pairing.hubs) || []; }

  function contenu(lg, d, o) {
    var t = T[lg], set = d.page.set, vg = d.page.vg || {}, c = canaux(d), hubs = liaisons(d);
    var paysOpts = PAYS.map(function (x) { return [x, x]; });
    if (vg.pays && PAYS.indexOf(vg.pays) < 0) { paysOpts.push([vg.pays, vg.pays]); }
    paysOpts.unshift(["", "—"]);
    var droite = hubs.length ? VR.chipc("ok", t.relie(hubs.length)) : VR.chipc("mut", t.nonRelie);
    // Champ d'une carte à bouton « Enregistrer » : la saisie reste dans le brouillon jusqu'à l'envoi accepté.
    var ch = function (k, reel, x) { return VR.fd(Object.assign(x, { k: k, value: VR.val(k, reel), mod: VR.modifie(k, reel), attrs: " data-note" + (x.attrs || "") })); };
    var pied = function (carte, texte, boutons) {
      return VR.p(texte, "margin:14px 0 0;font-size:13px;color:var(--mut);line-height:1.55") + VR.zoneMessage(carte) + '<div style="display:flex;gap:10px;flex-wrap:wrap;margin-top:14px">' + boutons + "</div>";
    };
    var html = VR.ph(t.h1, t.sous, droite) + '<div class="g">' +
      VR.card("c6", VR.panelHead("home", t.identite) + '<div class="fg fg2">' +
        ch("s:name", set.station.name || "", { label: t.nom, attrs: ' maxlength="64"' }) +
        ch("s:code", vg.code || "", { label: t.code, attrs: ' maxlength="9" placeholder="' + esc(d.vigie && d.vigie.code || "") + '"' }) +
        ch("s:commune", vg.commune || "", { label: t.commune, attrs: ' maxlength="64"' }) +
        ch("s:pays", vg.pays || "", { label: t.pays, ctl: "select", options: paysOpts }) + "</div>" +
        '<div class="fg" style="margin-top:12px">' + ch("s:tagline", set.station.tagline || "", { label: t.titre, hint: t.titreHint, attrs: ' maxlength="80"' }) + "</div>" +
        pied("identite", t.redemarreNom, VR.btn(t.enregistrer, "check", "pri", ' data-ra="identite"'))) +
      VR.card("c6", VR.panelHead("hub", t.hub, hubs.length ? t.hubRelie : t.hubNon) + '<div class="fg">' +
        VR.fd({ label: t.adresseHub, value: hubs.length ? hubs[0].url : (set.pairing_hint && set.pairing_hint.last) || t.aucunHub, ro: true }) +
        VR.fd({ label: t.idStation, value: t.idInconnu, ro: true, hint: t.idHint }) +
        VR.fd({ label: t.cle, value: hubs.some(function (h) { return h.token; }) ? "••••••••••••••••" : t.cleAucune, ro: true, hint: t.cleHint }) + "</div>" +
        '<div style="margin-top:14px"><a href="reglages-appairage.html" style="display:inline-flex;align-items:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;font:600 14px \'IBM Plex Sans\',sans-serif;color:var(--ink);border:1px solid var(--line)">' +
        VR.ico("hub", 16, "currentColor", 2) + esc(t.appairage) + "</a></div>") +
      VR.card("c12", VR.panelHead("bell", t.alertes) + '<div class="fg fg2">' +
        ch("n:ntfy", c.ntfy || "", { label: t.ntfy, attrs: masque(c, "ntfy", t) }) +
        ch("n:email_to", c.email_to || "", { label: t.courriel, attrs: masque(c, "email_to", t) }) +
        ch("n:min_level", c.min_level || "warning", { label: t.niveau, ctl: "select", options: [["info", t.nTout], ["warning", t.nAlertes], ["critical", t.nPannes]] }) +
        ch("n:quiet_s", c.quiet_s === undefined || c.quiet_s === null ? 300 : c.quiet_s, { label: t.silence, attrs: ' inputmode="numeric"' }) + "</div>" +
        pied("alertes", t.ensemble + " " + t.redemarre, VR.btn(t.enregistrer, "check", "pri", ' data-ra="alertes"') + VR.btn(t.essai, "bell", "sec", ' data-ra="essai"'))) +
      "</div>";
    return VR.inks(html) + "\n<!-- vigie:ajouts -->\n" + ajouts(t, lg, d);
  }

  function ajouts(t, lg, d) {
    var set = d.page.set, c = canaux(d), rx = VR.recepteurs(set), max = (d.vigie && d.vigie.max_receivers) || 4;
    var h = '<div class="g">' + VR.card("c12", VR.panelHead("sliders", t.plus) + VR.zoneMessage());
    // récepteurs
    var lignes = rx.map(function (q, i) {
      var lien = i === 0 ? "reglages.html" : "reglages-r" + (i + 1) + ".html";
      return '<div style="display:flex;align-items:center;gap:14px;padding:14px 0;border-top:' + (i ? "1px solid var(--line)" : "0") + ';flex-wrap:wrap"><div style="flex:1 1 220px;min-width:0">' +
        '<div style="font:500 14.5px ' + VR.MONO + ';color:var(--ink);overflow-wrap:anywhere">' + esc((i + 1) + " · " + VR.libelle(d, q.id)) + '</div><div style="font-size:13px;color:var(--mut)">' +
        esc((q.inputs || []).map(function (x) { return x.label; }).join(", ")) + (q.enabled === false ? " · " + t.suspendu : "") + "</div></div>" +
        ('<a href="' + lien + '" style="color:var(--ink);text-decoration:underline;text-underline-offset:3px">' + esc(t.ouvrir) + "</a>") + "</div>";
    }).join("");
    // Comme st_config_receivers : chaque récepteur branché compte, même en secours dans une chaîne.
    var nombre = (set.pipelines || []).reduce(function (n, p) {
      return n + (p.inputs || []).filter(function (x) {
        return x.kind !== "ntrip" && x.kind !== "chain" && x.role !== "ephemeris";
      }).length;
    }, 0);
    h += VR.card("c12", VR.panelHead("chip", t.rx, t.rxMeta(nombre, max)) + lignes + VR.p(t.auto, "margin:12px 0 0;font-size:13px;color:var(--mut)"));
    var libres = (set.ports || []).filter(function (p) { return !p.used; });
    // Le lien de l’Accueil désigne un port. Relire sa disponibilité et sa
    // vitesse sur la Station, sans jamais prendre une vitesse dans l’adresse.
    var propose = new URLSearchParams(location.search).get("port");
    var detecte = propose && ((d.vigie || {}).detectes || []).find(function (x) {
      return x.path === propose && x.state === "to_configure" && x.observations === true &&
        BAUDS.includes(x.baud) && libres.some(function (p) { return p.path === x.path; });
    });
    var appareil = detecte ? detecte.path : !propose && libres.length ? libres[0].path : "";
    var vitesse = detecte ? detecte.baud : 115200;
    var note = propose && !detecte ?
      (lg === "fr" ? "Ce port n'est plus disponible. Vérifiez le branchement et choisissez un port."
        : "This port is no longer available. Check the connection and choose a port.") : t.rxNote;
    var f = function (key, label, value, extra) { return VR.fd({ label: label, value: value || "", attrs: ' data-f="' + key + '"' + (extra || "") }); };
    var ajout = ' id="ajout-recepteur" tabindex="-1" aria-label="' + esc(t.rxAjout) + '"';
    h += nombre >= max ? VR.card("c12", VR.panelHead("chip", t.rxAjout) + VR.p(t.rxLimite(max), "margin:0"), ajout)
      : VR.formulaire({ titre: t.rxAjout, icone: "plus", note: note, attrs: ajout + ' data-form="rx"', champs:
      VR.fd({ label: t.port, ctl: "select", value: appareil, options: libres.map(function (p) { return [p.path, p.label + (p.device ? " → " + p.device : "")]; }).concat([["", t.tcp]]), attrs: ' data-f="device"' }) +
      VR.fd({ label: t.vitesse, ctl: "select", value: String(vitesse), options: BAUDS.map(function (b) { return [String(b), String(b)]; }), attrs: ' data-f="baud"' }) +
      f("address", t.adresse, "", ' placeholder="recepteur.local:5015"') + f("id", t.ident, "", ' maxlength="32"') + f("station_id", t.sid, "", ' inputmode="numeric"') + f("antenna", t.antenne, ""),
      boutons: VR.btn(t.rxAjouter, "plus", "pri", ' data-ra="rxAjout"') });
    // appareils branchés
    var dv = set.devices || { devices: [], missing: [] };
    var app = (dv.devices || []).map(function (x, i) {
      var u = x.usb || {}, used = (x.used_by || []).map(function (w) { return t.appUtilise(w.pipeline); }).join(", ");
      return '<tr><td>' + esc(x.model || [u.manufacturer, u.product].filter(Boolean).join(" ") || x.label || "") + '</td><td class="m">' + esc(x.tty || x.label || "") + "</td><td>" + esc(used || t.appLibre) +
        (x.detection && x.detection.state && x.detection.state !== "same_device" ? " · " + esc(VigieVue.detection(lg, x.detection)) : "") + "</td></tr>" + (i < 0 ? "" : "");
    }).concat((dv.missing || []).map(function (m) { return "<tr><td>" + esc(t.appUtilise(m.pipeline)) + '</td><td class="m">' + esc(m.device) + "</td><td>" + esc(t.appAbsent) + "</td></tr>"; })).join("");
    h += VR.card("c12", VR.panelHead("box", t.app, t.appMeta((dv.devices || []).length, (dv.missing || []).length)) +
      (app ? '<div class="tbl"><table style="min-width:560px"><tbody>' + app + "</tbody></table></div>" : VR.p(t.appAucun, "margin:0;font-size:14px;color:var(--mut)")));
    // antennes de l'IGS
    var av = d.page.ant;
    if (av) {
      h += VR.formulaire({ titre: t.igs, icone: "antenna", note: t.igsNote(av) + (av.erreur ? " " + t.igsErr(av.erreur) : ""), attrs: ' data-form="igs"',
        html: VR.swRow(t.igsTel, av.adresse || "", VR.sw(!!av.telechargement, t.igsTel, ' data-f="telechargement"')) + '<div class="fg fg2" style="margin-top:12px">' +
          VR.fd({ label: t.igsAdresse, value: av.adresse || "", attrs: ' data-f="adresse"' }) + "</div>",
        boutons: VR.btn(t.igsEnr, "check", "sec", ' data-ra="igsEnr"') + (av.telechargement ? VR.btn(t.igsMaj, "down", "sec", ' data-ra="igsMaj"') : "") });
    }
    // autres canaux d'alerte
    var mdp = function (key, label, has) { return VR.fd({ label: label, type: "password", value: "", attrs: ' data-f="' + key + '" autocomplete="off"' + (has ? ' placeholder="' + esc(t.garde) + '"' : "") }); };
    h += VR.formulaire({ titre: t.canaux, icone: "bell", note: t.canauxNote + " " + t.ensemble + " " + t.redemarre, attrs: ' data-form="canaux"', champs:
      mdp("ntfy_token", t.ntfyTok, c.ntfy_token) + f("webhook", t.webhook, c.webhook, masque(c, "webhook", t)) + mdp("webhook_token", t.webhookTok, c.webhook_token) +
      f("telegram_chat_id", t.tgId, c.telegram_chat_id, masque(c, "telegram_chat_id", t)) +
      mdp("telegram_token", t.tgTok, c.telegram_token) + f("email_smtp", t.smtp, c.email_smtp) +
      f("email_user", t.smtpUser, c.email_user, masque(c, "email_user", t)) +
      mdp("email_password", t.smtpMdp, c.email_password) + f("email_from", t.exp, c.email_from, masque(c, "email_from", t)),
      html: VR.swRow(t.resolu, "", VR.sw(c.resolved !== false, t.resolu, ' data-f="resolved"')) + VR.zoneMessage("canaux"),
      boutons: VR.btn(t.canauxEnr, "check", "pri", ' data-ra="canaux"') + (set.notify && set.notify.channels ? VR.btn(t.canauxRetirer, "x", "sec", ' data-ra="canauxRetirer"') : "") });
    // lecture protégée
    var prot = !!(set.login && set.login.read_protected);
    var verrou = !prot && (!d.page.login || !d.page.login.configured || d.page.login.origine || d.page.login.remote_blocked);
    h += VR.card("c12", VR.panelHead("user", t.acces) + VR.swRow(t.lecture,
      (verrou ? t.lectureAvant + " " : "") + t.lectureTxt, VR.sw(prot, t.lecture, ' data-ra="lecture"', verrou)));
    // copies
    var cp = set.copies || [];
    h += VR.card("c12", VR.panelHead("db", t.copies, t.copiesMeta(cp.length)) + (cp.length ? cp.slice(0, 20).map(function (x, i) {
      return '<div style="display:flex;align-items:center;gap:14px;padding:12px 0;border-top:' + (i ? "1px solid var(--line)" : "0") + ';flex-wrap:wrap"><div style="flex:1 1 260px;min-width:0;font:500 13px ' + VR.MONO + ';overflow-wrap:anywhere">' +
        esc(x.name) + '<div style="font:400 12px ' + VR.MONO + ';color:var(--mut)">' + esc(new Date(x.modified_utc).toLocaleString(lg === "fr" ? "fr-FR" : "en-GB")) + "</div></div>" +
        VR.btn(t.comparer, "eye", "sec", ' data-ra="comparer" data-nom="' + esc(x.name) + '"') + VR.btn(t.revenir, "retry", "sec", ' data-ra="revenir" data-nom="' + esc(x.name) + '"') + "</div>" +
        (diffAffiche && diffAffiche.name === x.name ? '<pre style="margin:0 0 12px;padding:12px;border:1px solid var(--line);border-radius:10px;background:var(--p2);font:12px/1.5 ' + VR.MONO + ';white-space:pre-wrap;overflow-wrap:anywhere">' +
          esc(t.diff(x.name) + "\n" + diffAffiche.lines) + "</pre>" : "");
    }).join("") : VR.p(t.aucuneCopie, "margin:0;font-size:14px;color:var(--mut)")));
    return h + "</div>";
  }

  // Ancienne ancre du mot de passe : la carte est dans Système › Machine.
  function ailleurs() { if (location.hash === "#mot-de-passe") { location.replace("systeme.html#mots-de-passe"); } }
  ailleurs();
  // Les champs n'existent qu'après lecture des réglages. Ne pas reprendre le focus aux rendus suivants.
  var cibleDemandee = location.hash;
  function rejoindre(racine) {
    if (cibleDemandee !== "#ajout-recepteur") { return; }
    var cible = racine.querySelector(cibleDemandee);
    if (!cible) { return; }
    cibleDemandee = "";
    VigieVue.montrer(cible);
    cible.focus({ preventScroll: true });
    cible.scrollIntoView({ block: "start" });
  }
  window.addEventListener("hashchange", function () {
    ailleurs();
    cibleDemandee = location.hash;
    rejoindre(document);
  });
  // La réponse 202 ne dit rien du résultat des envois. Attendre un nouveau bilan d'essai.
  var essaiEnCours = false;
  async function essaiAlerte(o, oa, t, lg, bouton) {
    if (essaiEnCours || bouton.disabled) { return; }
    essaiEnCours = bouton.disabled = true;
    var attente = lg === "fr" ? "Essai demandé. Résultat en attente." : "Test requested. Waiting for the result.";
    var inconnu = lg === "fr" ? "Résultat de l’essai inconnu." : "Test result unknown.";
    var accepte = false;
    function dernier(r) { return r && r.notify && r.notify.last_sent; }
    try {
      var ancien = dernier(await o.api("/api/settings"));
      var reponse = await o.api("/api/notify/test", { methode: "POST", corps: { action: "test" } });
      if (!reponse || reponse.queued !== true) { VR.annoncer(oa, inconnu, "err"); return; }
      accepte = true;
      VR.annoncer(oa, attente, "");
      for (var i = 0; i < 30; i++) {
        var recu = dernier(await o.api("/api/settings"));
        if (recu && recu.event === "test" && recu.at_utc && (!ancien || recu.at_utc !== ancien.at_utc)) {
          if (recu.ok === true) { VR.annoncer(oa, t.essaiOk, "ok"); }
          else if (recu.ok === false) {
            VR.annoncer(oa, lg === "fr" ? "Au moins un canal n’a pas reçu l’essai." : "At least one test delivery failed.", "err");
          } else { VR.annoncer(oa, inconnu, "err"); }
          return;
        }
        await new Promise(function (suite) { setTimeout(suite, 1000); });
      }
      VR.annoncer(oa, inconnu, "err");
    } catch (e) {
      VR.annoncer(oa, accepte ? inconnu : t.essaiNon(VR.erreurTexte(lg, e)), "err");
    } finally { essaiEnCours = bouton.disabled = false; }
  }
  function brancher(main, d, o) {
    var lg = o.langue(), t = T[lg], set = d.page.set;
    rejoindre(main);
    var on = function (act, fn) { main.querySelectorAll('[data-ra="' + act + '"]').forEach(function (b) { b.addEventListener("click", function () { fn(b); }); }); };
    // Identité et alertes : la saisie est notée sans rien envoyer.
    VR.brancherChamps(main, o);
    var champ = function (k) { return main.querySelector('[data-k="' + k + '"]').value.trim(); };
    // Pas « disabled » : le bouton garde le focus du clavier pendant l'envoi (un second clic est ignoré).
    if (envoi) { main.querySelectorAll('[data-ra="identite"], [data-ra="alertes"], [data-ra="canaux"]').forEach(function (b) { b.setAttribute("aria-disabled", "true"); }); }
    // `faire` rend la promesse de l'envoi ; refusé, la saisie reste et peut repartir telle quelle.
    var envoyer = function (faire) {
      envoi = true;
      faire().catch(function () { /* affiché */ }).then(function () { envoi = false; o.rendre(); });
    };
    // Code, commune et pays (vigie.json) d'abord, sans redémarrage ; puis nom et sous-titre
    // (station.toml), qui redémarrent la station : seulement ce qui change.
    on("identite", function () {
      if (envoi) { return; }
      var oi = VR.pour(o, "identite");
      var nom = champ("s:name"), titre = champ("s:tagline"), vg = d.page.vg || {}, corps = {}, soumis = Object.assign({}, VR.brouillon);
      if (!nom) { VR.annoncer(oi, t.nomVide, "err"); return; }
      ["code", "commune", "pays"].forEach(function (k) {
        var v = champ("s:" + k);
        if (v !== (vg[k] || "")) { corps[k] = k === "code" && !v ? null : v; }
      });
      var nomChange = nom !== (set.station.name || ""), titreChange = titre !== (set.station.tagline || ""), renommer = nomChange || titreChange, lieu = Object.keys(corps).length > 0;
      if (!renommer && !lieu) { VR.oublier("s:"); VR.annoncer(oi, t.rien, "ok"); return; }
      envoyer(function () {
        var p = !lieu ? Promise.resolve() : VR.ecrire(oi, lg, "/api/vigie/settings", corps).then(function () {
          d.page.vg = Object.assign({}, vg, corps);
          Object.keys(corps).forEach(function (k) { VR.ranger(soumis, "s:" + k); });
          if (!renommer) { VR.annoncer(oi, lg === "fr" ? "Enregistré." : "Saved.", "ok"); o.rafraichir(); }
        });
        return p.then(function () {
          // Le nom est toujours envoyé : resté tel quel, c'est celui du moment (changé peut-être ailleurs).
          return !renommer || nomChange ? nom : o.api("/api/settings").then(function (r) { return r.station.name; },
            function (e) { VR.annoncer(oi, VR.erreurTexte(lg, e), "err"); throw e; });
        }).then(function (n) {
          // Titre : null le laisse tel qu'il est dans la station, "" l'efface.
          return renommer && VR.appliquer(oi, lg, [{ op: "station_name", name: n, tagline: titreChange ? titre : null }], function () {
            set.station.name = n;
            if (titreChange) { set.station.tagline = titre; }
            return VR.ranger(soumis, "s:");
          });
        });
      });
    });
    // Alertes et autres canaux : un seul réglage de la station (notify_set remplace tout), et le courriel
    // demande à la fois un destinataire (carte « Alertes ») et un serveur (carte « Autres canaux »). Les deux
    // cartes partent donc ensemble ; ce qui n'est pas saisi est repris des réglages enregistrés.
    var formC = main.querySelector('[data-form="canaux"]');
    formC.querySelectorAll("[data-f]").forEach(function (el) {
      var k = el.getAttribute("data-f"), inter = el.getAttribute("role") === "switch";
      if (Object.prototype.hasOwnProperty.call(saisieCanaux, k)) {
        if (inter) { el.setAttribute("aria-checked", String(saisieCanaux[k])); } else { el.value = saisieCanaux[k]; }
      }
      if (inter) {
        VR.brancherSwitch(el, function () { saisieCanaux[k] = el.getAttribute("aria-checked") !== "true"; el.setAttribute("aria-checked", String(saisieCanaux[k])); });
      } else { el.addEventListener("input", function () { saisieCanaux[k] = el.value; }); }
    });
    // notify_set avec les saisies des deux cartes, ou tel qu'enregistré (`saisi` faux).
    var notif = function (saisi) {
      var c = canaux(d), quiet = c.quiet_s === undefined || c.quiet_s === null ? 300 : c.quiet_s, s = saisi ? champ("n:quiet_s") : String(quiet);
      var ch = { op: "notify_set", ntfy: saisi ? VR.txt(champ("n:ntfy")) : c.ntfy || null, email_to: saisi ? VR.txt(champ("n:email_to")) : c.email_to || null,
        min_level: (saisi && champ("n:min_level")) || c.min_level || "warning", quiet_s: s === "" ? 300 : /^\d+$/.test(s) ? Number(s) : null, resolved: c.resolved !== false };
      ["webhook", "telegram_chat_id", "email_smtp", "email_user", "email_from"].forEach(function (k) { ch[k] = c[k] || null; });
      if (saisi) {
        Object.keys(saisieCanaux).forEach(function (k) {
          var v = k === "resolved" ? saisieCanaux[k] : VR.txt(saisieCanaux[k]);
          if (v !== null || !/_token$|_password$/.test(k)) { ch[k] = v; } // jeton vide : inchangé
        });
      }
      // Un champ masqué est vide à l'affichage. Le vider après saisie
      // retire le compte, sans changer l'autre canal.
      function intact(k) { return !saisi || !(touches[k] || Object.prototype.hasOwnProperty.call(saisieCanaux, k)); }
      MASQUES.forEach(function (k) {
        if (c[k + "_masked"] && intact(k) && !(/^email_(user|from)$/.test(k) && !ch.email_to && !ch.keep_email_to)) { ch["keep_" + k] = true; }
      });
      return ch;
    };
    main.querySelectorAll('[data-k="n:ntfy"], [data-k="n:email_to"]').forEach(function (el) {
      el.addEventListener("input", function () { touches[el.getAttribute("data-k").slice(2)] = true; });
    });
    var alertesChangees = function () { return JSON.stringify(notif(true)) !== JSON.stringify(notif(false)); };
    var oublierAlertes = function () { VR.oublier("n:"); saisieCanaux = {}; touches = {}; };
    var enregistrerAlertes = function (carte) {
      if (envoi) { return; }
      var oa = VR.pour(o, carte), ch = notif(true);
      if (!alertesChangees()) { oublierAlertes(); VR.annoncer(oa, t.rien, "ok"); return; }
      if (ch.quiet_s === null) { VR.annoncer(oa, t.silenceFaux, "err"); return; }
      if (!["ntfy", "email_to", "webhook", "telegram_chat_id"].some(function (k) { return ch[k] || ch["keep_" + k]; })) { VR.annoncer(oa, t.aucunCanal, "err"); return; }
      var soumis = Object.assign({}, VR.brouillon), soumisC = Object.assign({}, saisieCanaux);
      envoyer(function () {
        return VR.appliquer(oa, lg, [ch], function () {
          var c = Object.assign({}, canaux(d));
          Object.keys(ch).forEach(function (k) { if (/_token$|_password$/.test(k)) { c[k] = true; } else if (k !== "op") { c[k] = ch[k]; } });
          MASQUES.forEach(function (k) { c[k + "_masked"] = !!ch["keep_" + k]; });
          touches = {};
          set.notify = Object.assign({}, set.notify, { channels: c });
          Object.keys(soumisC).forEach(function (k) { if (saisieCanaux[k] === soumisC[k]) { delete saisieCanaux[k]; } });
          return VR.ranger(soumis, "n:") && !Object.keys(saisieCanaux).length;
        });
      });
    };
    on("alertes", function () { enregistrerAlertes("alertes"); });
    on("canaux", function () { enregistrerAlertes("canaux"); });
    on("essai", function (bouton) {
      var oa = VR.pour(o, "alertes");
      if (alertesChangees()) { VR.annoncer(oa, t.essaiAvant, "err"); return; }
      return essaiAlerte(o, oa, t, lg, bouton);
    });
    // partie ajoutée
    on("rxAjout", function (b) {
      var f = VR.lire(b.closest("section")), input = f.device ? { kind: "serial", device: f.device, baud: Number(f.baud) || 115200 } : { kind: "tcp", address: (f.address || "").trim() };
      var sid = VR.lireNombre(f.station_id);
      var ajout = { op: "receiver_add", id: VR.txt(f.id), input: input, station_id: sid, antenna: VR.txt(f.antenna) };
      if (Array.isArray(set.pipelines) && !set.pipelines.length) ajout.rinex = true;
      VR.appliquer(o, lg, [ajout]).catch(function () { /* affiché */ });
    });
    var formIgs = main.querySelector('[data-form="igs"]');
    if (formIgs) {
      var swI = formIgs.querySelector('[role="switch"]');
      VR.brancherSwitch(swI, function () { swI.setAttribute("aria-checked", swI.getAttribute("aria-checked") === "true" ? "false" : "true"); });
    }
    on("igsEnr", function (b) {
      var f = VR.lire(b.closest("section"));
      VR.ecrire(o, lg, "/api/antennes/reglages", { telechargement: !!f.telechargement, adresse: VR.txt(f.adresse) }).then(function () { VR.annoncer(o, lg === "fr" ? "Enregistré." : "Saved.", "ok"); o.rafraichir(); }, function () { /* affiché */ });
    });
    on("igsMaj", function () { VR.ecrire(o, lg, "/api/antennes/mettre-a-jour", {}).then(function () { o.rafraichir(); }, function () { /* affiché */ }); });
    on("canauxRetirer", function (b) {
      if (b.getAttribute("data-confirme") !== "1") { b.setAttribute("data-confirme", "1"); b.lastChild.nodeValue = t.confirmer(t.canauxRetirer); return; }
      VR.appliquer(o, lg, [{ op: "notify_remove" }], oublierAlertes).catch(function () { /* affiché */ });
    });
    main.querySelectorAll('[data-ra="lecture"]').forEach(function (s) {
      VR.brancherSwitch(s, function () {
        var proteger = !(set.login && set.login.read_protected);
        var modifier = function () {
          VR.appliquer(o, lg, [{ op: "ui_read_protect", enabled: proteger }]).catch(function () { /* affiché */ });
        };
        if (proteger) { modifier(); }
        else { Vigie.confirmer(main, t.lectureQ, t.lectureTxt, t.lectureOui, modifier); }
      });
    });
    on("comparer", function (b) {
      var n = b.getAttribute("data-nom");
      if (diffAffiche && diffAffiche.name === n) { diffAffiche = null; o.rendre(); return; }
      o.api("/api/settings/copy-diff?name=" + encodeURIComponent(n)).then(function (r) {
        diffAffiche = { name: n, lines: (r.lines || []).map(function (l) { return (l.k === "-" ? "− " : l.k === "+" ? "+ " : "  ") + l.l; }).join("\n") };
        o.rendre();
      }, function (e) { VR.annoncer(o, VR.erreurTexte(lg, e), "err"); });
    });
    on("revenir", function (b) {
      if (b.getAttribute("data-confirme") !== "1") { b.setAttribute("data-confirme", "1"); b.lastChild.nodeValue = t.confirmer(t.revenir); return; }
      VR.appliquer(o, lg, [{ op: "config_restore", name: b.getAttribute("data-nom") }]).catch(function () { /* affiché */ });
    });
  }

  Vigie.page({
    onglet: "reglages.html", sous: "reglages-station.html", titre: { fr: "Réglages", en: "Settings" }, intervalle: 0,
    charger: function (api) {
      var lire = function (c) { return api(c).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); };
      return Promise.all([api("/api/settings"), lire("/api/vigie/settings"), lire("/api/vigie/reglages"), lire("/api/antennes"), lire("/api/login")])
        .then(function (r) { return { set: r[0], vg: r[1], rg: r[2], ant: r[3], login: r[4] }; });
    },
    contenu: contenu, brancher: brancher
  });
})();

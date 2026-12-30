// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : « Restaurer mes réglages », dans Système › Sauvegardes dès
// la première ouverture. Choisir un fichier, vérifier, confirmer :
//   POST /api/vigie/restauration/apercu    {file_b64}                 → ce qui sera repris, rien n'est écrit ;
//   POST /api/vigie/restauration/appliquer {file_b64, apercu, choix}  → la Station écrit, puis redémarre.
// La Station répond par des codes : tous les textes sont ici. Le fichier et les mots de passe saisis ne
// restent que dans cette page, en mémoire, jusqu'au succès, à « Annuler » ou au départ.
/* global SM, VigieSys */
var VigieResto = (function () {
  "use strict";
  var S = VigieSys, esc = S.esc, MAX = 160 * 1024, ROUTE = "/api/vigie/restauration";
  // [français, anglais] ; {…} : une valeur.
  var APERCU = {
    h1: ["Vérifiez avant de restaurer", "Check before restoring"],
    intro_station: ["Fichier de la Station du {date}. Rien n'a encore changé.", "Station file of {date}. Nothing has changed yet."],
    intro_rtkbase: ["Fichier RTKBase reconnu. Rien n'a encore changé.", "RTKBase file recognised. Nothing has changed yet."],
    repris: ["Repris", "Included"],
    completer: ["À compléter", "To complete"],
    non_repris: ["Non repris", "Not included"],
    rien_completer: ["Rien à compléter.", "Nothing to complete."],
    base: ["Base", "Base"],
    position: ["Position", "Position"],
    position_xyz: ["Position X, Y, Z", "Position X, Y, Z"],
    position_rx: ["celle envoyée par le récepteur", "the one sent by the receiver"],
    hauteur: ["Hauteur (ellipsoïde)", "Height (ellipsoid)"],
    h_antenne: ["Hauteur d'antenne", "Antenna height"],
    repere: ["Repère", "Frame"],
    antenne: ["Antenne", "Antenna"],
    recepteur: ["Récepteur", "Receiver"],
    caster: ["Caster", "Caster"],
    enreg: ["Enregistrements", "Recordings"],
    place_effacer: ["Carte presque pleine", "Card almost full"],
    place_effacer_x: ["les jours les plus anciens seront effacés à {seuil} %, ou dès qu'il restera moins de {place} libres, après 24 heures d'avertissement", "the oldest days will be deleted at {seuil}%, or as soon as less than {place} is free, after a 24-hour warning"],
    place_inconnue: ["1,5 à 3 Go, selon la carte,", "1.5 to 3 GB, depending on the card,"],
    alertes: ["Alertes", "Alerts"],
    mdps: ["Mots de passe", "Passwords"],
    hub: ["Liaison au hub", "Hub link"],
    mdps_fichier: ["dans le fichier", "in the file"],
    mdps_boitier: ["ceux de ce boîtier, gardés", "those of this box, kept"],
    hub_boitier: ["celle de ce boîtier, gardée", "the one of this box, kept"],
    hub_fichier: ["dans le fichier", "in the file"],
    auto: ["Sauvegarde automatique", "Automatic backup"],
    auto_x: ["vers {destination}", "to {destination}"],
    auto_cle: ["clé différente de celle de ce boîtier", "key different from the one of this box"],
    position_absente: ["Position non reprise : elle manque ou elle est illisible dans le fichier. Saisissez-la dans Réglages, puis allumez les envois.", "Position not included: it is missing or unreadable in the file. Enter it in Settings, then turn the outputs on."],
    meme_antenne: ["Tous les récepteurs prennent la position du principal : juste seulement s'ils partagent la même antenne. Sinon, corrigez dans Réglages.", "All receivers take the position of the main one: right only if they share the same antenna. Otherwise, correct it in Settings."],
    port: ["Port du récepteur", "Receiver port"],
    port_n: ["Port du récepteur · {nom}", "Receiver port · {nom}"],
    port_h: ["Vérifiez que c'est bien votre récepteur.", "Check that this is your receiver."],
    port_choisir: ["Choisir…", "Choose…"],
    port_tard: ["Plus tard", "Later"],
    port_aucun: ["Aucun récepteur branché : branchez-le, puis « Chercher de nouveau ».", "No receiver connected: connect it, then “Search again”."],
    chercher: ["Chercher de nouveau", "Search again"],
    vitesse: ["Vitesse du port illisible dans le fichier : 115200 mis à la place.", "Port speed unreadable in the file: 115200 used instead."],
    caster_port: ["{nom} : port illisible dans le fichier, 2101 mis à la place.", "{nom}: port unreadable in the file, 2101 used instead."],
    mdp_de: ["Mot de passe · {hote} · {montage}", "Password · {hote} · {montage}"],
    mdp_alerte: ["Mot de passe · alertes {nom}", "Password · alerts {nom}"],
    mdp_snmp: ["Communauté SNMP", "SNMP community"],
    mdp_local: ["Mot de passe · caster local · {montage}", "Password · local caster · {montage}"],
    adresse_alerte: ["Adresse d'alerte · {canal}", "Alert address · {canal}"],
    mdp_vide: ["Champ laissé vide : cet envoi reste arrêté, tout le reste est restauré.", "Field left empty: this output stays off, everything else is restored."],
    format_rx: ["Récepteur à régler en RTCM 3, UBX ou SBF : il envoie du « {format} », que la Station ne lit pas. À faire dans Réglages, après le redémarrage.", "Receiver to be set to RTCM 3, UBX or SBF: it sends “{format}”, which the Station cannot read. Do it in Settings, after the restart."],
    casters_choix: ["Envois à reprendre", "Outputs to include"],
    casters_h: ["Ce fichier ne dit pas lesquels étaient allumés. Éteignez ceux qui ne servent plus.", "This file does not say which ones were on. Turn off those no longer used."],
    doublon: ["Même caster et même point de montage que la ligne du dessus : laissé éteint.", "Same caster and mountpoint as the line above: left off."],
    nr_page: ["Mot de passe de la page", "Password of the page"],
    nr_page_x: ["celui de ce boîtier est gardé", "the one of this box is kept"],
    nr_hub: ["Liaison au hub", "Hub link"],
    nr_hub_x: ["à refaire dans Réglages › Appairage", "to be redone in Settings › Pairing"],
    nr_cle: ["Clé des mises à jour", "Update key"],
    nr_cle_x: ["celle de ce boîtier est gardée", "the one of this box is kept"],
    nr_cle_hub: ["Clé des mises à jour par le hub", "Key for updates from the hub"],
    nr_cle_page: ["Clé des mises à jour envoyées depuis la page", "Key for updates sent from the page"],
    nr_cle_page_x: ["celle du fichier n'est pas reprise", "the one in the file is not included"],
    maj_t: ["Mises à jour par le hub", "Updates by the hub"],
    maj_x: ["Le fichier donne à ce hub le droit d'installer des mises à jour sur ce boîtier. Cochez seulement si c'est votre propre sauvegarde ou si vous faites confiance à ce hub.",
      "The file gives this hub the right to install updates on this box. Select it only if this is your own backup or if you trust this hub."],
    maj_hub: ["Hub", "Hub"],
    maj_programme: ["programme de la Station", "Station program"],
    maj_recepteur: ["firmware du récepteur", "receiver firmware"],
    maj_cle: ["Clé de ce hub", "Key of this hub"],
    maj_oui: ["Autoriser ces mises à jour", "Allow these updates"],
    maj_non_x: ["Droit coupé : la liaison au hub est reprise sans lui. Un nouvel appairage le rendra possible.", "Right off: the hub link is included without it. Pairing again will make it possible."],
    maj_oui_x: ["Le hub garde le droit écrit dans le fichier.", "The hub keeps the right written in the file."],
    nr_rclone: ["Envoi vers le dépôt (rclone)", "Upload to the storage (rclone)"],
    nr_rclone_x: ["son accès est à régler de nouveau", "its access must be set again"],
    nr_local: ["Caster local et serveur RTCM", "Local caster and RTCM server"],
    nr_local_x: ["à allumer dans Réglages s'ils servaient", "to be turned on in Settings if they were used"],
    nr_enr: ["Enregistrement", "Recording"],
    nr_enr_x: ["à allumer dans Réglages s'il servait", "to be turned on in Settings if it was used"],
    nr_msgs: ["Choix des messages par caster", "Message choice per caster"],
    nr_msgs_x: ["à revoir dans Réglages", "to be reviewed in Settings"],
    nr_options: ["Options du récepteur par caster", "Receiver options per caster"],
    nr_options_x: ["sans équivalent : à revoir dans Réglages", "no equivalent: to be reviewed in Settings"],
    nr_caster: ["Caster {nom}", "Caster {nom}"],
    nr_caster_x: ["incomplet dans le fichier, ou récepteur inconnu", "incomplete in the file, or unknown receiver"],
    nr_recepteur: ["Récepteur {nom}", "Receiver {nom}"],
    nr_recepteur_x: ["sans port, ou sans envoi, dans le fichier", "no port, or no output, in the file"],
    nr_sept: ["Utilisateur du récepteur Septentrio", "Septentrio receiver user"],
    nr_sept_x: ["RTKBase le garde dans un autre fichier", "RTKBase keeps it in another file"],
    nr_sept_saisir: ["à saisir de nouveau", "to be typed again"],
    nr_sept_garde: ["celui de ce boîtier est gardé", "the one of this box is kept"],
    pied: ["La Station redémarre : environ 20 s sans diffusion.", "The Station restarts: about 20 s without broadcasting."],
    pied_deux: ["L'ancienne base envoie encore ? Choisissez « sans envoyer » : deux bases sous le même nom faussent les rovers. La liaison au hub sera alors à refaire.", "Is the old base still sending? Choose “without sending”: two bases under the same name mislead the rovers. The hub link will then have to be redone."],
    annuler: ["Annuler", "Cancel"],
    rest_envoi: ["Restaurer et envoyer", "Restore and send"],
    rest_sans: ["Restaurer sans envoyer", "Restore without sending"],
    rest_seul: ["Restaurer", "Restore"]
  };
  var FENETRES = {
    fait_t: ["Réglages restaurés", "Settings restored"],
    fait_x: ["La Station redémarre : la page revient toute seule.", "The Station restarts: the page comes back by itself."],
    fait_arret: ["Les envois sont arrêtés. Quand l'ancienne base sera éteinte, allumez-les dans Réglages.", "The outputs are off. Once the old base is off, turn them on in Settings."],
    fait_hub: ["La liaison au hub est à refaire dans Réglages › Appairage.", "The hub link must be redone in Settings › Pairing."],
    refus_t: ["Fichier non restauré", "File not restored"],
    doute_t: ["Pas de réponse", "No answer"],
    rien: ["Rien n'a changé.", "Nothing has changed."],
    autre: ["Choisir un autre fichier", "Choose another file"],
    maj: ["Mises à jour", "Updates"],
    fermer: ["Fermer", "Close"],
    detail: ["Détail : {detail}", "Detail: {detail}"]
  };
  var REFUS = {
    fichier_inconnu: ["Ce n'est ni un fichier de réglages de la Station, ni un settings.conf de RTKBase.", "This is neither a Station settings file nor an RTKBase settings.conf."],
    fichier_trop_gros: ["Ce fichier est trop gros pour être un fichier de réglages (160 Kio au plus).", "This file is too big to be a settings file (160 KiB at most)."],
    fichier_abime: ["Ce fichier est abîmé ou incomplet. Essayez une autre copie de ce fichier.", "This file is damaged or incomplete. Try another copy of this file."],
    fichier_plus_recent: ["Ce fichier vient d'une Station plus récente ({version}). Mettez d'abord celle-ci à jour (elle est en {ici}).", "This file comes from a newer Station ({version}). Update this one first (it runs {ici})."],
    fichier_refuse: ["La Station ne peut pas utiliser ces réglages.", "The Station cannot use these settings."],
    archive_cle: ["C'est une sauvegarde chiffrée automatique : elle s'ouvre hors de la Station, avec sa clé privée.", "This is an automatic encrypted backup: it opens outside the Station, with its private key."],
    rtkbase_sans_recepteur: ["Ce fichier RTKBase n'a pas de récepteur réglé : rien à reprendre.", "This RTKBase file has no receiver set: nothing to include."],
    apercu_perime: ["Les réglages ont changé pendant la vérification. Choisissez le fichier de nouveau.", "The settings changed during the check. Choose the file again."],
    envoi_sans_reponse: ["Choisissez « et envoyer » ou « sans envoyer ».", "Choose “and send” or “without sending”."],
    position_manquante: ["Sans position, les envois restent arrêtés : choisissez « sans envoyer ».", "Without a position, the outputs stay off: choose “without sending”."],
    port_double: ["Deux récepteurs ne peuvent pas avoir le même port.", "Two receivers cannot have the same port."],
    port_absent: ["Ce port n'est plus branché. Cherchez de nouveau.", "This port is no longer connected. Search again."],
    mdp_page_faux: ["Mot de passe de la page faux.", "Wrong page password."],
    secret_illisible: ["Ces mots de passe n'ont pas pu être lus sur le boîtier : {liste}. Le fichier n'a pas été fait.", "These passwords could not be read on the box: {liste}. The file was not made."],
    ecriture: ["Les réglages n'ont pas pu être écrits. La Station garde ceux d'avant.", "The settings could not be written. The Station keeps the previous ones."],
    existe: ["Cette Station a déjà des réglages. Ouvrez Système › Sauvegardes.", "This Station already has settings. Open System › Backups."],
    login_locked: ["Trop d'essais. Attendez un peu, puis réessayez.", "Too many attempts. Wait a little, then try again."],
    origine_locale: ["Connexion possible depuis le réseau local de la Station seulement. Connectez-vous de là, puis changez le mot de passe de la page.", "You can sign in from the Station's local network only. Sign in from there, then change the page password."],
    login_required: ["Connectez-vous d'abord.", "Log in first."],
    session_required: ["Cette action demande le mot de passe de la Station.", "This action requires the Station password."],
    login_setup_required: ["Accès à distance : choisissez d'abord un mot de passe depuis le réseau local", "Remote access: choose a password on the local network first"],
    origin_refused: ["Demande refusée. Ouvrez la page par l'adresse de la Station, puis recommencez.", "Request refused. Open the page at the Station's address, then try again."],
    restart_pending: ["Un changement vient d'être enregistré. Attendez le redémarrage, puis recommencez.", "A change has just been saved. Wait for the restart, then try again."],
    // Réponse perdue pendant l'application : la page ne sait pas si la Station a écrit.
    sans_reponse: ["La réponse de la Station s'est perdue : les réglages sont peut-être déjà restaurés. Attendez une minute, puis rouvrez la page pour vérifier.", "The Station's answer was lost: the settings may already be restored. Wait a minute, then open the page again to check."],
    autre_erreur: ["La Station n'a pas pu répondre. Rien n'a changé.", "The Station could not answer. Nothing has changed."]
  };

  function k(lg) { return lg === "en" ? 1 : 0; }
  function texte(b, cle, lg, v) {
    return b[cle][k(lg)].replace(/\{(\w+)\}/g, function (m, n) { return v && v[n] !== undefined && v[n] !== null ? String(v[n]) : m; });
  }
  function a(cle, lg, v) { return texte(APERCU, cle, lg, v); }
  function f(cle, lg, v) { return texte(FENETRES, cle, lg, v); }
  // Texte d'un refus (e : SM.Refus, ou {code, corps}) ; un code inconnu n'est jamais montré tel quel.
  function refus(e, lg) {
    var code = e && e.code, c = (e && e.corps) || {};
    if (code === "login_refused" || code === "current_password_refused") { code = "mdp_page_faux"; }
    if (!Object.prototype.hasOwnProperty.call(REFUS, code || "")) { code = "autre_erreur"; }
    var t = texte(REFUS, code, lg, { version: c.version, ici: c.ici, liste: Array.isArray(c.liste) ? c.liste.join(", ") : c.liste || c.detail });
    if (code === "fichier_refuse" && c.detail) { t += " " + f("detail", lg, { detail: c.detail }); }
    if (/^(fichier|archive|rtkbase)_/.test(code)) { t += " " + f("rien", lg); }
    return t;
  }

  function note(t) { return '<p style="margin:0;font-size:12.5px;line-height:1.5;color:var(--mut)">' + esc(t) + "</p>"; }
  function para(t) { return '<p style="margin:0;font-size:14px;line-height:1.55;color:var(--ink2)">' + esc(t) + "</p>"; }
  function pile(h) { return '<div style="display:flex;flex-direction:column;gap:16px">' + h + "</div>"; }
  function alerte(t) {
    return '<p style="margin:0;padding:12px 14px;border:1px solid var(--ink2);border-left-width:5px;border-radius:10px;font-size:14px;line-height:1.5;color:var(--ink)">' + esc(t) + "</p>";
  }
  function ligne(n, v) {
    return '<div style="display:flex;flex-wrap:wrap;justify-content:space-between;gap:2px 14px;padding:10px 0;border-top:1px solid var(--line);font-size:13.5px;line-height:1.45"><span style="color:var(--mut)">' +
      esc(n) + '</span><span style="color:var(--ink);text-align:right;overflow-wrap:anywhere;margin-left:auto">' + esc(v) + "</span></div>";
  }
  // Interrupteur : petit texte en gras et en couleur normale quand `fort`.
  function bascule(o) {
    return '<button type="button" class="tg" id="' + o.id + '" style="width:100%;padding:10px 14px 10px 12px" aria-pressed="' + (o.actif ? "true" : "false") + '"' + (o.attr || "") + ">" +
      S.ico(o.icone, 18) + '<span style="flex:1;min-width:0;text-align:left;overflow-wrap:anywhere">' + esc(o.titre) + "<small" + (o.fort ? ' style="color:var(--ink);font-weight:600"' : "") + ">" +
      esc(o.petit) + '</small></span><span class="k" aria-hidden="true"></span></button>';
  }
  function virgule(v, lg) { return lg === "en" ? String(v) : String(v).replace(".", ","); }

  // « Repris » : une ligne par élément.
  function repris(x, lg, plusieurs) {
    var nom = plusieurs && x.id ? " · " + x.id : "";
    switch (x.code) {
      case "base": case "repere": case "antenne": case "alertes": return [a(x.code, lg), x.nom];
      case "position": return [a("position", lg) + nom, virgule(x.lat, lg) + "° · " + virgule(x.lon, lg) + "°"];
      case "position_xyz": return [a("position_xyz", lg) + nom, [x.x, x.y, x.z].map(function (v) { return virgule(v, lg); }).join(" · ")];
      case "position_rx": return [a("position", lg) + nom, a("position_rx", lg)];
      case "hauteur": case "h_antenne": return [a(x.code, lg), virgule(x.m, lg) + " m"];
      case "recepteur":
        var port = x.vitesse ? (lg === "fr" ? "port série, " + x.vitesse + " bauds" : "serial port, " + x.vitesse + " baud") : x.adresse;
        return [a("recepteur", lg), [x.nom, port].filter(Boolean).join(" · ")];
      case "caster": return [a("caster", lg), x.host + " · " + x.mountpoint];
      case "enreg": return [a("enreg", lg), x.sorte + (x.version ? " " + x.version : "")];
      case "place_effacer": return [a("place_effacer", lg), a("place_effacer_x", lg, { seuil: x.seuil, place: x.sous ? S.taille(x.sous, lg) : a("place_inconnue", lg) })];
      case "mdps_fichier": case "mdps_boitier": return [a("mdps", lg), a(x.code, lg)];
      case "hub_fichier": case "hub_boitier": return [a("hub", lg), a(x.code, lg) + (x.host ? " · " + x.host : "")];
      case "auto": return [a("auto", lg), a("auto_x", lg, { destination: x.destination }) + (x.cle_differente ? " · " + a("auto_cle", lg) : "")];
      default: return null;
    }
  }
  function nonRepris(x, lg) {
    if (!APERCU[x.code]) { return null; }
    if (x.code === "nr_cle" && x.hub) { return [a("nr_cle_hub", lg), a("nr_cle_page_x", lg)]; }
    if (x.code === "nr_cle" && x.page) { return [a("nr_cle_page", lg), a("nr_cle_page_x", lg)]; }
    var v = x.code === "nr_sept" && x.raison ? "nr_sept_" + x.raison : x.code + "_x";
    return [a(x.code, lg, x), a(v, lg, x)];
  }
  var SAISIES = {
    mdp: function (x, lg) { return a("mdp_de", lg, { hote: x.host, montage: x.mountpoint }); },
    mdp_local: function (x, lg) { return a("mdp_local", lg, { montage: x.mountpoint }); },
    mdp_alerte: function (x, lg) { return a("mdp_alerte", lg, { nom: lg === "en" && x.nom === "courriel" ? "email" : x.nom }); },
    mdp_snmp: function (x, lg) { return a("mdp_snmp", lg); },
    adresse_alerte: function (x, lg) { return a("adresse_alerte", lg, x); }
  };

  // o = {rendre() : redessine la page, langue(), fenetre : options de SM.connexion}.
  function creer(o) {
    var V = null, occupe = false; // V : aperçu montré {b64, a, ports, secrets, casters, erreurs}
    var outils = { rafraichir: function () { return null; } };

    var choix = document.createElement("input");
    choix.type = "file"; choix.hidden = true; choix.id = "restoFichier";
    document.body.appendChild(choix);
    choix.addEventListener("change", function () {
      var fic = choix.files[0];
      choix.value = "";
      if (fic) { lire(fic); }
    });
    // Page quittée : rien n'attend dans le cache du navigateur, ni le fichier ni un mot de passe tapé.
    window.addEventListener("pagehide", function () { if (V) { oublier(); o.rendre(); } });

    function oublier() { V = null; }
    function envoyer(chemin, corps) { return SM.api(ROUTE + chemin, { methode: "POST", corps: corps, fenetre: o.fenetre }); }
    function ouvrirChoix() { choix.click(); }

    function lire(fic) {
      if (occupe) { return; }
      if (fic.size > MAX) { refuser({ code: "fichier_trop_gros" }, true); return; }
      occupe = true;
      var l = new FileReader();
      l.onerror = function () { occupe = false; refuser({ code: "fichier_abime" }, true); };
      l.onload = function () {
        var b64 = String(l.result).replace(/^[^,]*,?/, "");
        envoyer("/apercu", { file_b64: b64 }).then(function (r) {
          occupe = false;
          V = { b64: b64, a: r, ports: {}, secrets: {}, casters: {}, erreurs: {}, maj: false };
          (r.a_completer || []).forEach(function (x) { if (x.code === "caster_choix") { V.casters[x.id] = !x.doublon; } });
          o.rendre(); window.scrollTo(0, 0);
          var h = document.querySelector("[data-lang]:not([hidden]) main h1");
          if (h) { h.tabIndex = -1; h.focus({ preventScroll: true }); }
        }, function (e) { occupe = false; refuser(e, true); });
      };
      l.readAsDataURL(fic);
    }

    function refuser(e, autre) {
      var lg = o.langue(), b = S.fermerBtn(lg, !autre);
      if (autre || (e && e.code === "apercu_perime")) { b += S.btn(f("autre", lg), "", "ghost", null, " data-autre"); }
      if (e && e.code === "fichier_plus_recent") { b += S.lienBtn(f("maj", lg), "systeme-maj.html", "down", "var(--ink)"); }
      S.ouvrir(outils, S.resultatHtml("err", f(e && e.code === "sans_reponse" ? "doute_t" : "refus_t", lg), refus(e, lg), b), function (dlg) {
        var x = dlg.querySelector("[data-autre]");
        if (x) { x.addEventListener("click", function () { S.fermer(outils); ouvrirChoix(); }); }
      });
    }

    // ---- Aperçu
    function port(x, i, lg) {
      var l = V.a.ports || [], er = V.erreurs[x.id], v = V.ports[x.id];
      var seul = l.filter(function (p) { return p.sur; })[0];
      if (v !== undefined && v !== "" && v !== "?" && !l.some(function (p) { return p.path === v; })) { v = undefined; }
      if (v === undefined) { v = !l.length ? "" : seul ? seul.path : "?"; V.ports[x.id] = v; }
      var opts = (v === "?" || !seul) && l.length ? [["?", a("port_choisir", lg)]] : [];
      opts = opts.concat(l.map(function (p) { return [p.path, p.label]; }), [["", a("port_tard", lg)]]);
      return S.field(x.nom ? a("port_n", lg, x) : a("port", lg), v, { id: "restoPort" + i, kind: "select", opts: opts, cls: er ? "bad" : "",
        hint: er === "vide" ? a("completer", lg) : er ? texte(REFUS, er, lg) : l.length ? a("port_h", lg) : a("port_aucun", lg),
        attr: ' data-port="' + esc(x.id) + '" aria-describedby="restoPort' + i + 'h"' + (er ? ' aria-invalid="true"' : "") });
    }
    function completer(lg) {
      var l = V.a.a_completer || [], h = "", champs = "", saisies = "", inter = "", ports = 0;
      l.forEach(function (x, i) {
        if (x.code === "position_absente" || x.code === "meme_antenne") { h += alerte(a(x.code, lg)); }
        else if (x.code === "format_rx") { h += alerte(a("format_rx", lg, { format: x.nom })); }
        else if (x.code === "vitesse" || x.code === "caster_port") { h += para(a(x.code, lg, x)); }
        else if (x.code === "port") { ports++; champs += port(x, i, lg); }
        else if (x.code === "caster_choix") {
          inter += bascule({ id: "restoCaster" + i, icone: "hub", titre: x.host, petit: x.mountpoint, actif: V.casters[x.id], attr: ' data-caster="' + esc(x.id) + '"' });
          if (x.doublon) { inter += note(a("doublon", lg)); }
        } else if (SAISIES[x.code]) {
          saisies += S.field(SAISIES[x.code](x, lg), "", { id: "restoSecret" + i, attr: ' data-secret="' + esc(x.id) + '" autocomplete="off"' + (x.code === "adresse_alerte" ? ' inputmode="url"' : ' type="password"') });
        }
      });
      if (champs) { h += '<div class="fg">' + champs + "</div>"; }
      if (ports) { h += "<div>" + S.btn(a("chercher", lg), "retry", "ghost", null, ' id="restoChercher"') + "</div>"; }
      if (inter) {
        h += '<div class="mrow" role="group" aria-labelledby="restoCasters"><span class="ml" id="restoCasters" style="font-size:13px;font-weight:500;color:var(--ink2)">' + esc(a("casters_choix", lg)) + "</span>" + inter + "</div>" + note(a("casters_h", lg));
      }
      if (saisies) { h += '<div class="fg">' + saisies + "</div>" + note(a("mdp_vide", lg)); }
      return h ? S.card("sliders", a("completer", lg), "", pile(h), "c6") : "";
    }
    // Droit de mise à jour d'un hub venu du fichier : coupé d'origine, à cocher.
    function majHub(lg) {
      var l = V.a.hub_maj || [];
      if (!l.length) { return ""; }
      var h = l.map(function (x) {
        var quoi = [x.programme && a("maj_programme", lg), x.recepteur && a("maj_recepteur", lg)].filter(Boolean).join(", ");
        return ligne(a("maj_hub", lg), x.host + " · " + quoi) + (x.cle ? ligne(a("maj_cle", lg), x.cle) : "");
      }).join("");
      return S.card("hub", a("maj_t", lg), "", pile(para(a("maj_x", lg)) + "<div>" + h + "</div>" +
        bascule({ id: "restoMaj", icone: "down", titre: a("maj_oui", lg), petit: a(V.maj ? "maj_oui_x" : "maj_non_x", lg), actif: V.maj })), "c12");
    }
    function pied(lg) {
      var e = V.a.envoi, noir = "var(--ink)", t = e === "choix" ? a("pied_deux", lg) : e === "sans" ? texte(REFUS, "position_manquante", lg) : "";
      var b = S.btn(a("annuler", lg), "", "ghost", null, ' id="restoAnnuler"');
      if (e === "aucun") { b += S.btn(a("rest_seul", lg), "check", "solid", noir, ' id="restoSeul"'); }
      else { b += S.btn(a("rest_sans", lg), "", e === "choix" ? "ghost" : "solid", noir, ' id="restoSans"'); }
      if (e === "choix") { b += S.btn(a("rest_envoi", lg), "check", "solid", noir, ' id="restoEnvoi"'); }
      return '<div class="save"><span style="flex:1 1 300px;font-size:13.5px;line-height:1.5;color:var(--ink2)">' + (t ? esc(t) + "<br>" : "") + '<span style="color:var(--mut)">' + esc(a("pied", lg)) +
        '</span></span><div style="display:flex;gap:10px;flex-wrap:wrap">' + b + "</div></div>";
    }
    function html(lg) {
      var r = V.a, fic = r.file || {}, comp = completer(lg);
      var intro = r.kind === "rtkbase" ? a("intro_rtkbase", lg) : fic.date_ms ? a("intro_station", lg, { date: S.date(fic.date_ms, lg) }) :
        a("intro_station", lg).replace(/ (du|of) \{date\}/, "");
      var plusieurs = (r.repris || []).filter(function (x) { return /^position/.test(x.code); }).length > 1;
      var faire = function (l, g) { return (l || []).map(function (x) { return g(x, lg, plusieurs); }).filter(Boolean).map(function (x) { return ligne(x[0], x[1]); }).join(""); };
      var non = faire(r.non_repris, nonRepris);
      return S.inks(S.svgvars(S.pageHead(a("h1", lg), intro + (comp ? "" : " " + a("rien_completer", lg)), "") +
        '<div class="g">' + S.card("check", a("repris", lg), "", faire(r.repris, repris), comp ? "c6" : "c12") + comp + majHub(lg) + (non ? S.card("list", a("non_repris", lg), "", non, "c12") : "") + "</div>" + pied(lg)));
    }

    function chercher() {
      envoyer("/apercu", { file_b64: V.b64 }).then(function (r) { if (V) { V.a = r; V.erreurs = {}; o.rendre(); } }, function (e) { refuser(e); });
    }
    // Erreurs sous leurs champs ; le premier en faute prend le focus.
    function placer() {
      o.rendre();
      var x = document.querySelector("[data-lang]:not([hidden]) main [aria-invalid=true]");
      if (x) { x.focus(); }
    }
    function restaurer(envoi) {
      if (occupe || !V) { return; }
      V.erreurs = {};
      Object.keys(V.ports).forEach(function (id) { if (V.ports[id] === "?") { V.erreurs[id] = "vide"; } });
      if (Object.keys(V.erreurs).length) { placer(); return; }
      var c = { ports: V.ports, secrets: {}, casters: V.casters };
      Object.keys(V.secrets).forEach(function (id) { if (V.secrets[id]) { c.secrets[id] = V.secrets[id]; } });
      if (envoi !== undefined) { c.envoyer = envoi; }
      if (envoi && (V.a.hub_maj || []).length) { c.hub_maj = V.maj; }
      occupe = true;
      envoyer("/appliquer", { file_b64: V.b64, apercu: V.a.apercu, choix: c }).then(function (r) {
        occupe = false; oublier(); o.rendre();
        fait(r || {});
      }, function (e) {
        occupe = false;
        if (V && e.corps && e.corps.champ && (e.code === "port_double" || e.code === "port_absent")) { V.erreurs[e.corps.champ] = e.code; placer(); return; }
        refuser(e.statut ? e : { code: "sans_reponse" });
      });
    }
    // Fenêtre finale : la page revient seule, sauf s'il reste quelque chose à lire.
    function fait(r) {
      var lg = o.langue(), lisible = r.outputs_off || r.hub_off, lu = !lisible, prete = false;
      var t = f("fait_x", lg) + (r.outputs_off ? " " + f("fait_arret", lg) : "") + (r.hub_off ? " " + f("fait_hub", lg) : "");
      var partir = function () { if (lu && prete) { location.assign("accueil.html"); } };
      S.ouvrir(outils, S.resultatHtml("ok", f("fait_t", lg), t, lisible ? S.btn(f("fermer", lg), "", "solid", "var(--ink)", " data-lu") : ""), function (dlg) {
        var b = dlg.querySelector("[data-lu]");
        if (b) { b.addEventListener("click", function () { b.disabled = true; lu = true; partir(); }); }
      }, true);
      var debut = Date.now();
      var attendre = function () {
        fetch("/api/status", { cache: "no-store" }).then(function (x) { return x.json(); }).then(function (s) {
          // La Station d'avant répond encore un instant : celle qui compte a démarré après la demande.
          var passe = (Date.now() - debut) / 1000;
          if (s && !s.setup && (!(s.uptime_s >= passe) || passe > 60)) { prete = true; partir(); return; }
          encore();
        }, encore);
      };
      var encore = function () { if (Date.now() - debut < 180000) { setTimeout(attendre, 2000); } };
      setTimeout(attendre, 4000);
    }

    function brancher(main) {
      var lie = function (id, g) { var x = main.querySelector("#" + id); if (x) { x.addEventListener("click", g); } };
      main.querySelectorAll("[data-port]").forEach(function (x) {
        x.addEventListener("change", function () { V.ports[x.getAttribute("data-port")] = x.value; });
      });
      main.querySelectorAll("[data-secret]").forEach(function (x) {
        // Jamais dans le balisage : la valeur ne vit que dans le champ.
        var id = x.getAttribute("data-secret");
        x.value = V.secrets[id] || "";
        x.addEventListener("input", function () { V.secrets[id] = x.value; });
      });
      main.querySelectorAll("[data-caster]").forEach(function (x) {
        x.addEventListener("click", function () { var id = x.getAttribute("data-caster"); V.casters[id] = !V.casters[id]; x.setAttribute("aria-pressed", V.casters[id] ? "true" : "false"); });
      });
      lie("restoMaj", function () { V.maj = !V.maj; o.rendre(); });
      lie("restoChercher", chercher);
      lie("restoAnnuler", function () { oublier(); o.rendre(); window.scrollTo(0, 0); });
      lie("restoSeul", function () { restaurer(); });
      lie("restoSans", function () { restaurer(false); });
      lie("restoEnvoi", function () { restaurer(true); });
    }

    return { actif: function () { return !!V; }, choisir: ouvrirChoix, html: html, brancher: brancher };
  }

  return { creer: creer, refus: refus, bascule: bascule, note: note, para: para, pile: pile };
})();

// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « État », sous-onglet « Liaisons », avec la fenêtre
// « Relancer la liaison au hub » et ses deux issues (réussite, échec). Design : dessins
// etat-liaisons.html, etat-liaison-relancer.html, etat-liaison-relancee.html,
// etat-liaison-echec.html (generateur : subpages.py etat_liaisons, complements.py liaison). Données
// réelles (D6) :
//   /api/status (chaînes, entrées, sorties, `clients` des serveurs locaux, hub) ; /api/monitor (nom du
//   boîtier) ; /api/hub/history (temps de réponse du hub, 24 heures) ;
//   /api/vigie/rovers (codé en C23 : rovers servis par le caster de la Station, identifiant masqué,
//   solution et distance tirées de leur GGA ; ceux d'un caster extérieur ne sont connus que de lui) ;
//   POST /api/vigie/hub/relancer et GET /api/vigie/hub/relance (codés en C23 : relance de la liaison
//   au hub et son résultat).
// Fenêtres : adresse « #relancer » (confirmation) et « #resultat » (dernière relance) ; le bouton les
// ouvre sans recharger la page.
// Partie ajoutée (ancien écran : détail de chaque sortie, erreur et prochain essai ; détail de la
// liaison au hub) : après <!-- vigie:ajouts -->.
/* global VigieVue, Vigie, VigieEtat */
(function () {
  "use strict";
  var E = VigieEtat, esc = E.esc, MONO = E.MONO;
  var fen = location.hash === "#relancer" ? "relancer" : location.hash === "#resultat" ? "resultat" : null;
  var envoi = null; // relance en cours : {asked_ms, fin} ; résultat d'un refus : {erreur}
  var minuterie = 0;
  var conseil = null; // conseil choisi : {chaine, code, patch, mp, ok, texte}
  var faits = {}; // conseils appliqués dans cette page : "chaîne:code" → vrai
  var echOuvert = location.hash === "#echanges", echLignes = {};
  var viserEchanges = echOuvert;
  window.addEventListener("hashchange", function () {
    var volet = document.querySelector("main [data-echanges]");
    if (volet && location.hash === "#echanges") {
      echLignes = {};
      if (volet.open) { redessinerEchanges(); }
      else { volet.open = true; }
      VigieVue.montrer(volet);
      volet.scrollIntoView();
    }
  });
  var redessinerEchanges;

  var T = {
    fr: {
      titre: "Liaisons", intro: "Le chemin des corrections, de l'antenne jusqu'aux rovers, et l'état de chaque étape.",
      relancer: "Relancer la liaison au hub", chemin: "Chemin des corrections", toutVa: "Aucune anomalie signalée", sansSortie: "Aucune sortie de diffusion", externe: "Nombre inconnu ici", rien: "Rien de réglé",
      aVoir: function (n) { return n + " étape" + (n > 1 ? "s" : "") + " à vérifier"; },
      antennes: "Antennes", rx: function (n) { return n + " récepteur" + (n > 1 ? "s" : ""); },
      boitier: "Ce boîtier", hub: "Hub", aucunHub: "aucun hub", relie: "relié", injoignable: "injoignable", attente: "en attente",
      casters: "Casters", sorties: function (n) { return n + " sortie" + (n > 1 ? "s" : ""); }, rovers: "Rovers", locaux: "Clients locaux", connectes: function (n) { return n + " connecté" + (n > 1 ? "s" : ""); },
      sortiesT: "Sorties", actives: function (n) { return n + " sortie" + (n > 1 ? "s" : "") + " active" + (n > 1 ? "s" : ""); },
      cols: ["Récepteur", "Destination", "Point de montage", "Dernière écriture RTCM", "Clients locaux", "État"],
      jamais: "Jamais écrit", aucunClient: "Aucun client", observation: "Observation", horsRtcm: "Format RINEX", fileDepuis: "En attente ",
      precisionAge: "Âge de la dernière trame RTCM entièrement écrite par la Station depuis son démarrage. L’âge de la dernière observation apparaît séparément. Pour un serveur, cette mesure porte sur le dernier client servi. La réception par la destination reste à vérifier.",
      local: function (p) { return "caster de la station" + (p ? " :" + p : ""); }, fichiers: "fichiers", serveur: function (p) { return "serveur TCP" + (p ? " :" + p : ""); }, serie: "port série",
      etats: { connected: ["ok", "Connecté"], listening: ["ok", "En écoute"], writing: ["ok", "Enregistre"], connecting: ["warn", "Connexion"], error: ["err", "Injoignable"],
        refused: ["err", "Refusé"], conflict: ["err", "Conflit"], disabled: ["mut", "Suspendue"], idle: ["mut", "En attente"],
        waiting_data: ["warn", "Attend le récepteur"], retry: ["warn", "Nouvel essai"], auth_refused: ["err", "Mot de passe refusé"], not_found: ["err", "Point de montage inconnu"] },
      // sortie reliée mais destination trop lente (`freshness` de /api/status, propre au C)
      enRetard: "En retard",
      retard: function (f) {
        return " Données en attente depuis " + age("fr", f.pending_age_ms || 0) + " (au plus " + Math.round((f.max_age_ms || 0) / 1000) +
          " s) ; trames écartées car trop vieilles : " + (f.stale_frames || 0) + " ; coupures pour retard : " + (f.late_cuts || 0) + ".";
      },
      roversT: "Rovers connectés", affiches: function (n) { return n + " affiché" + (n > 1 ? "s" : ""); },
      roversCols: ["Rover", "Point de montage", "Distance", "Solution", "Connecté depuis", "Diagnostic du témoin"],
      sol: { fixed: ["ok", "fixe RTK"], float: ["warn", "flottant"], dgnss: ["warn", "DGNSS"], single: ["warn", "autonome"], none: ["mut", "sans position"], other: ["mut", "autre"] },
      solInconnue: "inconnue", distInconnue: "inconnue",
      masques: "Les noms des rovers sont masqués : la Station montre un identifiant tiré au hasard à son démarrage, jamais leur adresse ni leur position.",
      noteExterne: "Pour connaître les rovers connectés à un caster extérieur, consultez ce caster.",
      rtt: "Temps de réponse du hub", ms24: "ms, 24 heures", rttAria: "Temps de réponse du hub sur 24 heures",
      blocs: {
        rovers: { titre: "Rovers connectés", icone: "user", vide: "Les rovers servis apparaîtront ici au premier rover connecté.", fonction: "caster de la station", reglage: "Réglages › Récepteur 1",
          raison: "Le caster ne dit plus qui est connecté." },
        hub: { titre: "Temps de réponse du hub", icone: "hub", vide: "Le temps de réponse du hub apparaîtra ici après les premières réponses du hub.", fonction: "liaison au hub", reglage: "Réglages › Appairage",
          raison: "L'historique du temps de réponse ne se lit pas." },
        hubHist: { titre: "Temps de réponse du hub", icone: "hub", vide: "", fonction: "historiques", reglage: "Réglages › Données", raison: "" },
        sorties: { titre: "Sorties", icone: "cast", vide: "Les sorties de la station (hub, caster, fichiers) apparaîtront ici dès qu'une sortie est déclarée.", raison: "" }
      },
      // fenêtres
      dlgTitre: "Relancer la liaison au hub ?",
      dlgP1: "La station refait tout de suite un échange avec le hub, sans attendre le prochain essai. Les rovers continuent de recevoir leurs corrections pendant ce temps : la diffusion n'est pas touchée.",
      dlgP2: "À faire si le hub dit ne plus recevoir la station alors qu’ici tout fonctionne.",
      dlgSansHub: "Aucun hub n'est réglé sur cette Station : il n'y a pas de liaison à relancer.",
      annuler: "Annuler", relancerBtn: "Relancer la liaison", enCours: "Relance en cours…", fermer: "Fermer",
      okTitre: "Liaison relancée",
      okTxt: function (rtt, h, av, ap) {
        return (rtt !== null ? "Le hub a répondu en " + rtt + " ms, à " + h + "." : "Le hub a répondu à " + h + ".") +
          (ap === null ? " La révision des réglages envoyés par le hub n'est pas connue." : av === ap ? " Les réglages envoyés par le hub sont les mêmes qu’avant (révision " + ap + ")." :
            " Le hub a envoyé de nouveaux réglages (révision " + (av === null ? "?" : av) + ", puis " + ap + ").");
      },
      errTitre: "La liaison n’a pas pu être relancée",
      errTxt: function (e, s) {
        return (e ? "Le hub n’a pas répondu : " + e + "." : "Le hub n’a pas répondu.") + " La diffusion vers les rovers continue. La station réessaie seule" + (s !== null ? " dans " + (s < 60 ? s + " secondes" : E.duree(s)) : "") +
          ". Vérifiez la connexion Internet du site, ou regardez le diagnostic du réseau.";
      },
      delai: "pas de réponse en 15 secondes", refus: function (e) { return "La relance a été refusée : " + e + "."; },
      voirDiag: "Voir le diagnostic du réseau",
      aucuneTitre: "Aucune relance demandée", aucuneTxt: "Aucune relance de la liaison au hub n'a été demandée depuis le démarrage de la Station.",
      // partie ajoutée
      detailSorties: "Détail des sorties", nouvelEssai: function (s) { return " Nouvel essai dans " + E.duree(s) + "."; },
      kinds: { ntrip: "Caster", ntrip_caster: "Caster de la station", tcp_server: "Serveur TCP", serial: "Port série", file: "Fichiers", rinex: "RINEX" },
      liaisonHub: "Liaison au hub", adresse: "Adresse", etat: "État", revision: "Révision des réglages", erreur: "Dernière erreur", prochain: "Prochain essai",
      derniereRelance: "Dernière relance", aucune: "aucune", dans: function (s) { return "dans " + E.duree(s); },
      hubEtats: { ok: "relié", error: "injoignable", refused: "refusé", starting: "démarrage", disabled: "suspendu" },
      relOk: function (h) { return "réussie à " + h; }, relErr: function (h) { return "échouée à " + h; }, relAttente: "en cours",
      // conseils du hub sur le flux (ancienne page Rust : renderAdvice ; POST /api/advice/apply)
      conseils: "Conseils du hub sur le flux", conseilsRx: function (r) { return "récepteur " + r; },
      conseilsIntro: "À appliquer vous-même, ou par le bouton quand un réglage est proposé.",
      conseil: "Conseil : ", appliquer: "Appliquer", applique: function (q) { return "Appliqué le " + q + "."; },
      patch: function (pt, mp) {
        return pt.op === "drop_types" ? "Réglage proposé : retirer " + (pt.types || []).join(", ") + " de la sortie vers " + mp + "."
          : pt.op === "glonass_biases" ? "Réglage proposé : émettre la 1230 « alignés, biais nuls » — seulement si votre récepteur aligne ses observations GLONASS (u-blox F9/X20, Unicore, Septentrio réglés ainsi)." : "";
      },
      conseilTitre: "Appliquer le conseil du hub ?", conseilQ: "Réécrire station.toml (copie gardée) et redémarrer la station ?",
      conseilEnCours: "Relecture du conseil et réécriture de la configuration…", conseilOk: "Réglage appliqué. La station redémarre…",
      conseilOkTitre: "Conseil appliqué", conseilErrTitre: "Le conseil n'a pas été appliqué",
      conseilConnexion: "Connectez-vous (mot de passe de la Station) pour appliquer un conseil.",
      // échanges avec le hub (ancienne page Rust : hubx.js ; GET /api/hub/exchanges)
      echanges: "Échanges avec le hub", echangesResume: "Échanges avec le hub (requêtes, réponses et corps JSON masqués)",
      echangesNb: function (n) { return n + " échange(s) en mémoire (400 au plus)"; }, exporter: "Exporter en JSON",
      echangesNote: "Le jeton et les champs sensibles connus sont masqués. Les corps non JSON ou trop grands ne sont pas conservés. Cliquez une ligne pour voir le détail.",
      echCols: ["Heure", "Requête", "Réponse", "Durée", "Octets envoyés / reçus"], echAucun: "Aucun échange pour l'instant.", reseau: "réseau",
      echIllisible: "Échanges illisibles pour l'instant."
    },
    en: {
      titre: "Links", intro: "The path of the corrections, from the antenna to the rovers, and the state of each step.",
      relancer: "Restart the hub link", chemin: "Correction path", toutVa: "No issues reported", sansSortie: "No broadcast output", externe: "Count unknown here", rien: "Nothing configured",
      aVoir: function (n) { return n + " step" + (n > 1 ? "s" : "") + " to check"; },
      antennes: "Antennas", rx: function (n) { return n + " receiver" + (n > 1 ? "s" : ""); },
      boitier: "This box", hub: "Hub", aucunHub: "no hub", relie: "linked", injoignable: "unreachable", attente: "waiting",
      casters: "Casters", sorties: function (n) { return n + " output" + (n > 1 ? "s" : ""); }, rovers: "Rovers", locaux: "Local clients", connectes: function (n) { return n + " connected"; },
      sortiesT: "Outputs", actives: function (n) { return n + " active output" + (n > 1 ? "s" : ""); },
      cols: ["Receiver", "Destination", "Mountpoint", "Last RTCM write", "Local clients", "Status"],
      jamais: "Never written", aucunClient: "No client", observation: "Observation", horsRtcm: "RINEX format", fileDepuis: "Queued ",
      precisionAge: "Age of the last complete RTCM frame written during this run. The last observation is shown separately. For a server, this measures the last client written to. Check reception at the destination separately.",
      local: function (p) { return "station caster" + (p ? " :" + p : ""); }, fichiers: "files", serveur: function (p) { return "TCP server" + (p ? " :" + p : ""); }, serie: "serial port",
      etats: { connected: ["ok", "Connected"], listening: ["ok", "Listening"], writing: ["ok", "Recording"], connecting: ["warn", "Connecting"], error: ["err", "Unreachable"],
        refused: ["err", "Refused"], conflict: ["err", "Conflict"], disabled: ["mut", "Suspended"], idle: ["mut", "Waiting"],
        waiting_data: ["warn", "Waiting for the receiver"], retry: ["warn", "Retrying"], auth_refused: ["err", "Password refused"], not_found: ["err", "Unknown mountpoint"] },
      // output linked but destination too slow (`freshness` of /api/status, C only)
      enRetard: "Late",
      retard: function (f) {
        return " Data waiting for " + age("en", f.pending_age_ms || 0) + " (at most " + Math.round((f.max_age_ms || 0) / 1000) +
          " s); frames dropped as too old: " + (f.stale_frames || 0) + "; disconnections for lateness: " + (f.late_cuts || 0) + ".";
      },
      roversT: "Connected rovers", affiches: function (n) { return n + " shown"; },
      roversCols: ["Rover", "Mountpoint", "Distance", "Solution", "Connected for", "Witness diagnostics"],
      sol: { fixed: ["ok", "RTK fixed"], float: ["warn", "float"], dgnss: ["warn", "DGNSS"], single: ["warn", "standalone"], none: ["mut", "no position"], other: ["mut", "other"] },
      solInconnue: "unknown", distInconnue: "unknown",
      masques: "Rover names are masked: the Station shows an identifier drawn at random at start-up, never their address or position.",
      noteExterne: "Check the external caster for its connected rovers.",
      rtt: "Hub response time", ms24: "ms, 24 hours", rttAria: "Hub response time over 24 hours",
      blocs: {
        rovers: { titre: "Connected rovers", icone: "user", vide: "The rovers served will appear here when the first rover connects.", fonction: "station caster", reglage: "Settings › Receiver 1",
          raison: "The caster no longer says who is connected." },
        hub: { titre: "Hub response time", icone: "hub", vide: "The hub response time will appear here after the first answers from the hub.", fonction: "hub link", reglage: "Settings › Pairing",
          raison: "The response time history cannot be read." },
        hubHist: { titre: "Hub response time", icone: "hub", vide: "", fonction: "history", reglage: "Settings › Data", raison: "" },
        sorties: { titre: "Outputs", icone: "cast", vide: "The station outputs (hub, caster, files) will appear here as soon as an output is declared.", raison: "" }
      },
      dlgTitre: "Restart the hub link?",
      dlgP1: "The station makes a new exchange with the hub right away, without waiting for the next attempt. Rovers keep receiving their corrections meanwhile: broadcasting is not touched.",
      dlgP2: "Use it when the hub says it no longer receives the station while everything works here.",
      dlgSansHub: "No hub is set on this Station: there is no link to restart.",
      annuler: "Cancel", relancerBtn: "Restart the link", enCours: "Restarting…", fermer: "Close",
      okTitre: "Link restarted",
      okTxt: function (rtt, h, av, ap) {
        return (rtt !== null ? "The hub answered in " + rtt + " ms, at " + h + "." : "The hub answered at " + h + ".") +
          (ap === null ? " The revision of the settings sent by the hub is not known." : av === ap ? " The settings sent by the hub are the same as before (revision " + ap + ")." :
            " The hub sent new settings (revision " + (av === null ? "?" : av) + ", then " + ap + ").");
      },
      errTitre: "The link could not be restarted",
      errTxt: function (e, s) {
        return (e ? "The hub did not answer: " + e + "." : "The hub did not answer.") + " Broadcasting to rovers goes on. The station retries on its own" + (s !== null ? " in " + (s < 60 ? s + " seconds" : E.duree(s)) : "") +
          ". Check the site Internet connection, or look at the network diagnosis.";
      },
      delai: "no answer within 15 seconds", refus: function (e) { return "The restart was refused: " + e + "."; },
      voirDiag: "See the network diagnosis",
      aucuneTitre: "No restart requested", aucuneTxt: "No restart of the hub link has been requested since the Station started.",
      detailSorties: "Output details", nouvelEssai: function (s) { return " Next attempt in " + E.duree(s) + "."; },
      kinds: { ntrip: "Caster", ntrip_caster: "Station caster", tcp_server: "TCP server", serial: "Serial port", file: "Files", rinex: "RINEX" },
      liaisonHub: "Hub link", adresse: "Address", etat: "State", revision: "Settings revision", erreur: "Last error", prochain: "Next attempt",
      derniereRelance: "Last restart", aucune: "none", dans: function (s) { return "in " + E.duree(s); },
      hubEtats: { ok: "linked", error: "unreachable", refused: "refused", starting: "starting", disabled: "suspended" },
      relOk: function (h) { return "succeeded at " + h; }, relErr: function (h) { return "failed at " + h; }, relAttente: "in progress",
      conseils: "Hub advice on the stream", conseilsRx: function (r) { return "receiver " + r; },
      conseilsIntro: "Apply it yourself, or with the button when a setting is proposed.",
      conseil: "Advice: ", appliquer: "Apply", applique: function (q) { return "Applied on " + q + "."; },
      patch: function (pt, mp) {
        return pt.op === "drop_types" ? "Proposed setting: remove " + (pt.types || []).join(", ") + " from the output to " + mp + "."
          : pt.op === "glonass_biases" ? "Proposed setting: send 1230 “aligned, zero biases” — only if your receiver aligns its GLONASS observations (u-blox F9/X20, Unicore, Septentrio set that way)." : "";
      },
      conseilTitre: "Apply the hub advice?", conseilQ: "Rewrite station.toml (copy kept) and restart the station?",
      conseilEnCours: "Reading the advice again and rewriting the configuration…", conseilOk: "Setting applied. The station restarts…",
      conseilOkTitre: "Advice applied", conseilErrTitre: "The advice was not applied",
      conseilConnexion: "Sign in (Station password) to apply advice.",
      echanges: "Exchanges with the hub", echangesResume: "Exchanges with the hub (requests, answers and masked JSON bodies)",
      echangesNb: function (n) { return n + " exchange(s) in memory (400 at most)"; }, exporter: "Export as JSON",
      echangesNote: "The token and known sensitive fields are masked. Non-JSON or too large bodies are not kept. Click a row to see the details.",
      echCols: ["Time", "Request", "Answer", "Duration", "Bytes sent / received"], echAucun: "No exchange yet.", reseau: "network",
      echIllisible: "Exchanges unreadable for now."
    }
  };

  function hubDe(st) { var h = st.hub || (Array.isArray(st.hubs) ? st.hubs[0] : null); return h && h.state !== "disabled" ? h : (h || null); }
  function port(label) { var m = /:(\d+)/.exec(String(label || "")); return m ? m[1] : ""; }
  function hote(label) { var m = /^(?:[a-z]+:\/\/)?([^:/\s]+)/i.exec(String(label || "")); return m ? m[1] : String(label || ""); }
  // Au dixième de seconde sous une minute, puis « 12 min » ou « 3 h 12 » : une longue coupure se lit d'un coup d'œil.
  function age(lg, ms) { var s = ms / 1000; return s < 59.95 ? Vigie.nombre(s, lg, 1) + " s" : E.duree(Math.round(s)); }
  function pointMontage(o) { var m = /\/([^/\s]+)$/.exec(String(o.label || "")); return m ? m[1] : null; }

  function bloc(lg, cle, etat, cls, o, lien) {
    var b = T[lg].blocs[cle];
    var c = E.carte(lg, { icone: b.icone, titre: b.titre, vide: b.vide, fonction: b.fonction, reglage: b.fonction ? [b.reglage, o.adresse(lien || "reglages.html")] : null, raison: b.raison },
      etat, "etat-liaisons.html");
    return '<section class="p ' + cls + '">' + c.tete + c.corps + "</section>";
  }

  function noeud(icon, titre, sous, kind) {
    var col = { ok: "var(--ok)", warn: "var(--warn)", err: "var(--err)", mut: "var(--mut)" }[kind];
    return '<div class="etape-liaison"><div style="width:56px;height:56px;border-radius:16px;display:flex;align-items:center;justify-content:center;background:var(--p2);border:1px solid ' +
      E.a(col, 40) + ";color:" + col + '">' + E.ico(icon, 26) + "</div>" + '<div style="font-weight:600;font-size:14.5px">' + esc(titre) + '</div><div style="font-family:' + MONO + ';font-size:12px;color:var(--mut)">' + esc(sous) + "</div></div>";
  }

  function enRetard(x) {
    return x.freshness && x.freshness.late && E.ACTIVES[x.state];
  }

  function chemin(lg, chs, st, pg) {
    var t = T[lg], h = hubDe(st);
    var recoit = chs.filter(function (p) { var e = E.entreeActive(p); return e && e.state === "receiving"; }).length;
    var diff = [];
    chs.forEach(function (p) { diff = diff.concat(E.diffusions(p)); });
    var retard = diff.some(enRetard);
    // Seuls les serveurs locaux connaissent leur nombre de connexions.
    var locaux = diff.filter(function (x) { return x.kind === "ntrip_caster" || x.kind === "tcp_server"; });
    var externe = diff.some(function (x) { return x.kind === "ntrip"; });
    var clients = locaux.length && locaux.every(function (x) { return E.nb(x.clients) !== null; }) ?
      locaux.reduce(function (s, x) { return s + E.nb(x.clients); }, 0) : null;
    var act = diff.filter(function (x) { return E.ACTIVES[x.state]; }).length;
    var mon = pg.monitor && pg.monitor.host ? pg.monitor.host.hostname : null;
    var rtt = pg.hubH && E.nb(pg.hubH.rtt_ms) !== null ? Math.round(pg.hubH.rtt_ms) : null;
    var et = [
      ["antenna", t.antennes, t.rx(chs.length), !chs.length ? "mut" : recoit === chs.length ? "ok" : recoit ? "warn" : "err"],
      ["box", t.boitier, mon || "—", "ok"],
      ["hub", t.hub, !h ? t.aucunHub : h.state === "ok" ? (rtt !== null ? rtt + " ms" : t.relie) : h.state === "error" || h.state === "refused" ? t.injoignable : t.attente,
        !h ? "mut" : h.state === "ok" ? "ok" : h.state === "error" || h.state === "refused" ? "err" : "warn"],
      ["cast", t.casters, retard ? t.enRetard : t.sorties(diff.length), !diff.length ? "mut" : !retard && act === diff.length ? "ok" : act ? "warn" : "err"],
      ["user", locaux.length ? t.locaux : t.rovers, clients !== null ? t.connectes(clients) : !locaux.length && externe ? t.externe : "—", clients ? "ok" : "mut"]
    ];
    var n = et.filter(function (x) { return x[3] === "warn" || x[3] === "err"; }).length;
    var c = et.map(function (x, j) {
      return noeud(x[0], x[1], x[2], x[3]) + (j < et.length - 1 ? '<div class="trait-liaison" aria-hidden="true"></div>' : "");
    }).join("");
    var note = externe ? '<p class="note-rtcm">' + esc(t.noteExterne) + "</p>" : "";
    return E.card("hub", t.chemin, !chs.length ? t.rien : n ? t.aVoir(n) : diff.length ? t.toutVa : t.sansSortie, '<div class="chemin-liaisons">' + c + "</div>" + note, "c12");
  }

  // Sur téléphone chaque valeur reprend le titre de sa colonne. Les lecteurs
  // d'écran disposent déjà des en-têtes du tableau, quelle que soit sa largeur.
  function ligne(titres, valeurs, mono, attr) {
    return "<tr" + (attr || "") + ">" + valeurs.map(function (html, i) {
      return "<td" + (mono.indexOf(i) >= 0 ? ' class="m"' : "") + '><span class="lib-col" aria-hidden="true">' +
        esc(titres[i]) + "</span><span>" + html + "</span></td>";
    }).join("") + "</tr>";
  }

  // Un enregistrement coupé l'a été par l'utilisateur : ce n'est pas une panne.
  function etatSortie(lg, x) {
    if (x.stopping) { return ["mut", lg === "fr" ? "Arrêt en cours" : "Stopping"]; }
    if (x.state === "disabled" && (x.kind === "rinex" || x.kind === "file")) { return ["mut", lg === "fr" ? "Arrêté par vous" : "Stopped by you"]; }
    return T[lg].etats[x.state] || ["warn", String(x.state || "")];
  }
  function ageEcriture(lg, ms) {
    if (ms === null) { return T[lg].jamais; }
    var n = E.nb(ms);
    return n === null || n < 0 ? "—" : age(lg, n);
  }
  function ecritures(lg, mesure, x) {
    var t = T[lg];
    if (x.kind === "rinex") { return esc(t.horsRtcm); }
    var dernier = mesure ? mesure.rtcm_age_ms : undefined;
    var correction = mesure ? mesure.correction_age_ms : undefined;
    // Rien d'écrit : une seule ligne. Un serveur sans client attend, ce n'est pas une panne.
    if (dernier === null && (correction === null || correction === undefined)) {
      var serveur = x.kind === "ntrip_caster" || x.kind === "tcp_server";
      return '<span data-age-rtcm>' + esc(serveur && x.clients === 0 ? t.aucunClient : t.jamais) + "</span>";
    }
    var obs = correction !== undefined ? '<br><small data-age-observation>' + esc(t.observation + " · " + ageEcriture(lg, correction)) + "</small>" : "";
    return '<span data-age-rtcm>' + esc(ageEcriture(lg, dernier)) + "</span>" + obs;
  }
  // Rover de contrôle : le dernier résultat, seulement sur les sorties où il est allumé.
  function relecture(lg, controle, maintenant) {
    if (!controle) { return ""; }
    var fr = lg === "fr", age_s = Math.round((maintenant - E.nb(controle.checked_ms)) / 1000), etat = controle.state;
    var recent = E.nb(controle.checked_ms) !== null && age_s >= 0 && age_s <= 120;
    var texte = etat === "ok" && recent ? (fr ? "flux relu il y a " + age_s + " s" : "stream read back " + age_s + " s ago")
      : etat === "different" ? (fr ? "flux différent, vérifiez le point de montage et les messages envoyés" : "different stream, check the mount point and the messages sent")
      : etat === "auth_required" ? (fr ? "le caster refuse la relecture sans mot de passe" : "the caster refuses reading without a password")
      : etat === "one_epoch" || etat === "stale" ? (fr ? "progression non confirmée" : "progress not confirmed")
      : etat === "ok" || etat === "waiting" || etat === "checking" ? (fr ? "vérification en cours" : "check in progress")
      : fr ? "relecture impossible" : "reading back failed";
    return "<br><small data-relecture>" + esc((fr ? "Rover de contrôle : " : "Check rover: ") + texte) + "</small>";
  }
  // Ce que le flux du récepteur a montré d'incohérent ; rien à dire : rien d'écrit.
  function incoherences(lg, chs, info, rtcm) {
    var fr = lg === "fr", releves = rtcm && rtcm.known && Array.isArray(rtcm.integrity) ? rtcm.integrity : [];
    return chs.map(function (p, k) {
      var v = releves.find(function (x) { return x && x.chain === p.id; }) || {}, dits = [];
      if (v.mixed_epochs || v.time_reversals) { dits.push(fr ? "Incohérence de temps observée dans le flux du récepteur." : "Time inconsistency seen in the receiver stream."); }
      if (v.itrf_changes || v.offset_confirmations) { dits.push(fr ? "La position annoncée par le récepteur a changé. Vérifiez les coordonnées et le repère." : "The position announced by the receiver has changed. Check the coordinates and the frame."); }
      return dits.length ? '<p class="note-rtcm" data-incoherence>' + esc((k + 1) + " · " + E.nomRx(p, info, k) + " · " + dits.join(" ")) + "</p>" : "";
    }).join("");
  }
  function sorties(lg, chs, info, rtcm, o) {
    var t = T[lg], rows = [], act = 0;
    var ages = rtcm && rtcm.known && Array.isArray(rtcm.corrections) ? rtcm.corrections : [];
    var maintenant = E.nb(o.maintenant) || Date.now();
    chs.forEach(function (p, k) {
      (Array.isArray(p.outputs) ? p.outputs : []).forEach(function (x, index) {
        var fr = enRetard(x) ? x.freshness : null;
        var etat = fr ? ["warn", t.enRetard] : etatSortie(lg, x);
        if (E.ACTIVES[x.state]) { act++; }
        var caster = x.kind === "ntrip" ? hote(x.label) : x.kind === "ntrip_caster" ? t.local(port(x.label)) : x.kind === "tcp_server" ? t.serveur(port(x.label)) : x.kind === "serial" ? t.serie : t.fichiers;
        var mesure = ages.find(function (a) { return a && a.chain === p.id && a.index === index; });
        var releve = rtcm && Array.isArray(rtcm.outputs) ? rtcm.outputs.find(function (a) { return a && a.chain === p.id && a.index === index; }) : null;
        var file = fr && E.nb(fr.pending_age_ms) !== null ?
          "<br><small>" + esc(t.fileDepuis + age(lg, fr.pending_age_ms)) + "</small>" : "";
        var cl = (x.kind === "ntrip_caster" || x.kind === "tcp_server") && E.nb(x.clients) !== null ? String(x.clients) : "—";
        rows.push(ligne(t.cols, [
          esc((k + 1) + " · " + E.nomRx(p, info, k)), esc(caster), esc(pointMontage(x) || "—"),
          ecritures(lg, mesure, x), esc(cl), E.chipc(etat[0], etat[1]) + file + relecture(lg, releve && releve.rover_check, maintenant)
        ], [1, 2, 3, 4]));
      });
    });
    if (!rows.length) { return bloc(lg, "sorties", "vide", "c7", o); }
    return E.card("cast", t.sortiesT, t.actives(act), E.tbl(t.cols, rows, 680) +
      '<p class="note-rtcm">' + esc(t.precisionAge) + "</p>" + incoherences(lg, chs, info, rtcm), "c7 tableau-liaisons");
  }

  // L'écriture est propre à cette connexion. Le retour GGA peut venir d'un
  // rover qui utilise une autre source de corrections, ou ne rien préciser.
  function temoin(lg, p, x) {
    var fr = lg === "fr", e = E.entreeActive(p);
    var obs = E.nb(x.observation_age_ms), gga = E.nb(x.gga_age_s), diff = E.nb(x.differential_age_s);
    var entree = !e ? (fr ? "entrée inconnue" : "input unknown") : e.state === "receiving" ?
      (fr ? "réception" : "receiving") : (fr ? "vérifier l’entrée" : "check input");
    var ecriture = obs !== null && obs >= 0 ? (fr ? "Observation écrite · " : "Observation written · ") + age(lg, obs) :
      x.observation_age_ms === null ? (fr ? "Aucune observation écrite" : "No observation written") :
        (fr ? "Écriture inconnue" : "Write unknown");
    var retour = gga === null || gga < 0 ? (fr ? "Âge GGA inconnu" : "GGA age unknown") :
      (gga > 30 ? (fr ? "GGA ancienne · " : "Old GGA · ") : "GGA · ") + age(lg, gga * 1000);
    var declare = diff !== null && diff >= 0 ?
      (fr ? "Âge différentiel déclaré · " : "Reported differential age · ") + Vigie.nombre(diff, lg, 1) + " s" :
      (fr ? "Âge différentiel non déclaré" : "Differential age not reported");
    return [p.id + " · " + entree, ecriture, retour, declare].map(function (v) { return esc(v); }).join("<br>");
  }

  function rovers(lg, chs, pg, o) {
    var t = T[lg], r = pg.rovers;
    if (!chs.length) return bloc(lg, "rovers", "vide", "c5", o);
    if (!r || !Array.isArray(r.rovers) || r.known === false) { return bloc(lg, "rovers", "inconnu", "c5", o); }
    if (!r.local_casters) { return bloc(lg, "rovers", "coupe", "c5", o, "reglages.html"); }
    var chaines = new Map(chs.map(function (p) { return [p.id, p]; }));
    var liste = r.rovers.filter(function (x) { return chaines.has(x.chain); });
    if (!liste.length) { return bloc(lg, "rovers", "vide", "c5", o); }
    var now = Date.now();
    var rows = liste.map(function (x) {
      var s = x.solution && t.sol[x.solution] ? t.sol[x.solution] : null;
      var ancienne = E.nb(x.gga_age_s) === null || x.gga_age_s < 0 || x.gga_age_s > 30;
      return ligne(t.roversCols, [
        esc("Rover " + String(x.id || "").toUpperCase()), esc(x.mountpoint || "—"),
        esc(E.nb(x.dist_km) !== null ? Vigie.nombre(x.dist_km, lg, 1) + " km" : t.distInconnue),
        s ? E.chipc(ancienne ? "mut" : s[0], s[1]) : E.chipc("mut", t.solInconnue),
        esc(E.nb(x.since_ms) !== null ? E.duree((now - x.since_ms) / 1000) : "—"),
        temoin(lg, chaines.get(x.chain), x)
      ], [0, 1, 2, 4]);
    });
    var aide = lg === "fr" ?
      "Repérez le rover témoin par son identifiant et son montage. Vérifiez que les âges de l’écriture et de la GGA restent faibles au fil des relevés. Après 30 s sans GGA, la solution est ancienne. Le champ 13 indique l’âge différentiel lors de cette GGA. Seul le rover peut confirmer la source utilisée." :
      "Find the witness by ID and mountpoint. Check that the write and GGA ages stay low across samples. After 30 s without GGA the solution is old. Field 13 gives the differential age at that GGA. Only the rover can confirm the source used.";
    return E.card("user", t.roversT, t.affiches(liste.length), '<p class="note-rtcm">' + esc(aide) + "</p>" +
      E.tbl(t.roversCols, rows, 760) +
       '<p style="margin:12px 0 0;font-size:12.5px;color:var(--mut)">' + esc(t.masques) + "</p>", "c5 tableau-liaisons temoins");
  }

  function reponse(lg, st, pg, o) {
    var t = T[lg], h = hubDe(st), hh = pg.hubH;
    if (!h) { return bloc(lg, "hub", "coupe", "c12", o, "reglages-appairage.html"); }
    if (!hh) { return bloc(lg, "hub", "inconnu", "c12", o); }
    if (hh.enabled === false) { return bloc(lg, "hubHist", "coupe", "c12", o, "reglages-donnees.html"); }
    var now = E.nb(st.now_ms) || Date.now(), debut = now - 86400000, max = 0, prec = null;
    var pts = (Array.isArray(hh.points) ? hh.points : []).filter(function (x) { return E.nb(x.t) !== null && E.nb(x.mean_ms) !== null && x.t >= debut; })
      .sort(function (x, y) { return x.t - y.t; }).map(function (x) {
        var saut = prec !== null && x.t - prec > 15 * 60000;
        prec = x.t; max = Math.max(max, x.mean_ms);
        return [(x.t - debut) / 86400000, x.mean_ms, saut];
      });
    if (!pts.length) { return bloc(lg, "hub", "vide", "c12", o); }
    var hi = Math.max(100, Math.ceil(max / 50) * 50);
    return E.card("clock", t.rtt, t.ms24, E.lineChart([{ nom: t.hub, points: pts, col: "var(--G)", dash: "" }], 0, hi, 160, E.axe24(lg, now), [String(hi), String(hi / 2), "0"], t.rttAria), "c12");
  }

  // ---- conseils du hub sur le flux : une carte par liaison qui en donne (stream_advice du hub).
  function liaisonDe(st, id) {
    var hs = Array.isArray(st.hubs) ? st.hubs : [];
    return hs.filter(function (h) { return h.pipeline === id; })[0] || ((st.pipelines || []).length < 2 ? hubDe(st) : null);
  }
  function conseilsDe(st, id) {
    var h = liaisonDe(st, id), r = h && h.resources && h.resources.stream_advice, b = (r && r.body) || {};
    return { mp: b.mountpoint || "", liste: Array.isArray(b.findings) ? b.findings.filter(function (f) { return f && typeof f.code === "string"; }) : [] };
  }
  function cartesConseils(lg, chs, info, st) {
    var t = T[lg], o = [];
    chs.forEach(function (p, k) {
      var c = conseilsDe(st, p.id);
      if (!c.liste.length) { return; }
      var h = '<p style="margin:0 0 6px;font-size:13px;color:var(--mut)">' + esc(t.conseilsIntro) + "</p>";
      h += c.liste.map(function (f) {
        var fait = (Array.isArray(st.advice_applied) ? st.advice_applied : []).filter(function (x) {
          return x.pipeline === p.id && x.code === f.code && Date.now() - Date.parse(x.at_utc) < 30 * 60000;
        }).pop();
        var col = f.severity === "warning" ? "var(--warnt)" : "var(--ink2)";
        var x = '<div style="padding:10px 0;border-top:1px solid var(--line)"><p style="margin:0 0 4px;font-size:13.5px;line-height:1.5;color:' + col + '">' + esc(f.effect || f.code) + "</p>";
        if (f.rtkbase_action) { x += '<p style="margin:0 0 4px;font-size:13px;color:var(--ink2)">' + esc(t.conseil + f.rtkbase_action) + "</p>"; }
        if (f.station_patch) {
          if (fait) { x += '<p style="margin:0 0 4px;font-size:13px;color:var(--okt)">' + esc(t.applique(E.date(Date.parse(fait.at_utc), lg) + " " + E.heureSeconde(Date.parse(fait.at_utc)))) + "</p>"; }
          else {
            x += '<p style="margin:0 0 6px;font-size:13px;color:var(--ink2)">' + esc(t.patch(f.station_patch, c.mp)) + "</p>" +
              E.btn(t.appliquer, "check", "ghost", null, ' data-conseil="' + esc(p.id) + '" data-code="' + esc(f.code) + '"' + (faits[p.id + ":" + f.code] ? " disabled" : ""));
          }
        }
        return x + '<p style="margin:4px 0 0;font-family:' + MONO + ';font-size:11.5px;color:var(--mut)">' + esc(f.code) + "</p></div>";
      }).join("");
      o.push(E.card("hub", t.conseils, t.conseilsRx((k + 1) + " · " + E.nomRx(p, info, k)), h, "c6"));
    });
    return o;
  }
  // ---- échanges avec le hub (volet replié ; lu seulement quand il est ouvert)
  function niveau(x) {
    if (x.status === null || x.status === undefined) { return "err"; }
    return x.status < 300 ? "ok" : x.status === 403 || x.status === 404 || x.status === 409 ? "warn" : "err";
  }
  function carteEchanges(lg, pg) {
    var t = T[lg], liste = pg.echanges && Array.isArray(pg.echanges.exchanges) ? pg.echanges.exchanges : null;
    var corps = "";
    if (echOuvert) {
      if (!liste) { corps = '<p style="margin:8px 0 0;font-size:13.5px;color:var(--mut)">' + esc(t.echIllisible) + "</p>"; }
      else {
        var rows = liste.slice().reverse().map(function (x) {
          var cle = String(x.at_utc) + " " + String(x.path), q = new Date(x.at_utc);
          var ouvert = echLignes[cle] === undefined ? location.hash === "#echanges" : echLignes[cle];
          var st = x.status !== null && x.status !== undefined ? x.status + (x.code ? " " + x.code : "") : "— " + (x.code || t.reseau);
          var col = { ok: "var(--okt)", warn: "var(--warnt)", err: "var(--errt)" }[niveau(x)];
          var hh = isFinite(q.getTime()) ? E.heureSeconde(q.getTime()) + "." + String(q.getMilliseconds()).padStart(3, "0") : "—";
          return ligne(t.echCols, [
            esc(hh), esc(String(x.method || "") + " " + String(x.path || "")),
            '<span style="font-weight:600;color:' + col + '">' + esc(st) + "</span>",
            esc(String(E.nb(x.ms) !== null ? x.ms : "—") + " ms"), esc(String(x.sent) + " / " + String(x.received))
          ], [0, 1, 2, 3, 4], ' data-echange="' + esc(cle) + '" tabindex="0" aria-expanded="' + (ouvert ? "true" : "false") + '" style="cursor:pointer"') +
            (ouvert ? '<tr><td colspan="5"><pre style="margin:4px 0 8px;padding:8px;max-height:320px;overflow:auto;font-size:12px;white-space:pre-wrap;word-break:break-word;background:var(--p2);border-radius:8px">' +
              esc(typeof x.body === "string" ? x.body : JSON.stringify(x.body === undefined ? null : x.body, null, 1)) + "</pre></td></tr>" : "");
        });
        corps = '<div style="display:flex;gap:12px;align-items:center;flex-wrap:wrap;margin:8px 0;font-size:13px;color:var(--mut)"><span>' + esc(t.echangesNb(liste.length)) + "</span>" +
          E.lienBtn(t.exporter, "/api/hub/exchanges?n=400", "down", null, ' download="echanges-hub.json"') + "</div>" +
          '<p style="margin:0 0 8px;font-size:12.5px;color:var(--mut)">' + esc(t.echangesNote) + "</p>" +
          (rows.length ? E.tbl(t.echCols, rows, 640) : '<p style="margin:0;font-size:13.5px;color:var(--mut)">' + esc(t.echAucun) + "</p>");
      }
    }
    return E.card("list", t.echanges, "", '<details data-echanges' + (echOuvert ? " open" : "") + '><summary style="cursor:pointer;min-height:32px;font-size:14px">' + esc(t.echangesResume) + "</summary>" + corps + "</details>", "c12 tableau-liaisons");
  }

  // Instantané volontaire, par type et par destination NTRIP. Aucun hôte,
  // identifiant local, secret, nom de récepteur ou emplacement dans le relevé.
  function trajets(chs, st, pg) {
    var rtcm = pg.rtcm, chemins = [];
    if (!rtcm || !rtcm.known || !Array.isArray(rtcm.outputs) || !Number.isSafeInteger(st.now_ms) || st.now_ms <= 0 || st.now_ms > 8640000000000000 - 5000) { return chemins; }
    rtcm.outputs.forEach(function (s) {
      if (!s || !Number.isInteger(s.index) || s.index < 0 || !Array.isArray(s.types) ||
          typeof s.mountpoint !== "string" || !/^[A-Za-z0-9._-]{1,100}$/.test(s.mountpoint)) { return; }
      var k = chs.findIndex(function (p) { return p.id === s.chain; }), p = chs[k];
      var sortie = p && Array.isArray(p.outputs) && p.outputs[s.index];
      if (!sortie || sortie.kind !== "ntrip" || (sortie.mountpoint || pointMontage(sortie)) !== s.mountpoint) { return; }
      var e = E.entreeActive(p);
      var types = s.types.filter(function (x) { return x && Number.isInteger(x.type) && x.type > 0 && x.type < 4096; });
      if (types.length) { chemins.push({ rx: k + 1, index: s.index, mp: s.mountpoint, entree: e && e.last_frame_ms,
        produits: p.types || {}, types: types, at: st.now_ms }); }
    });
    return chemins;
  }

  function releve(chemin, x) {
    function date(v) { return Number.isSafeInteger(v) && v > 0 && v <= chemin.at + 5000 ? v : null; }
    var produit = chemin.produits[x.type], ecrit = x.sent > 0 ? date(x.last_ms) : null;
    var etat = ["excluded", "pending", "not_produced", "sent"].includes(x.state) ? x.state : "unavailable";
    if (etat === "sent" && !ecrit) { etat = "unavailable"; }
    return { format: "rtkc-path-1", mountpoint: chemin.mp, at_ms: chemin.at, type: x.type,
      input_ms: date(chemin.entree), produced_ms: produit && produit.count > 0 ? date(produit.last_ms) : null,
      written_ms: ecrit, state: etat, reason: ["drop", "keep", "pipeline", "osnma"].includes(x.reason) ? x.reason : null };
  }

  function comparer(chemins, lg, bouton) {
    var fr = lg === "fr", volet = document.createElement("dialog");
    volet.style.cssText = "width:min(92vw,540px);max-height:88vh;overflow:auto;background:var(--p);color:var(--ink);border:1px solid var(--line);border-radius:14px;padding:20px";
    function ajouter(tag, texte) {
      var e = document.createElement(tag);
      e.textContent = texte || "";
      volet.appendChild(e);
      return e;
    }
    function choix(titre) {
      var e = ajouter("label", titre), select = document.createElement("select");
      select.style.cssText = "display:block;width:100%;margin:5px 0 12px;min-height:44px";
      e.appendChild(select);
      return select;
    }
    var titre = fr ? "Comparer avec le Hub" : "Compare with Hub";
    volet.setAttribute("aria-label", titre);
    ajouter("h2", titre);
    ajouter("p", fr ? "Choisissez la sortie reliée à ce Hub. Copiez le relevé dans la fiche de la base, sous Chronologie. Il reste valable deux minutes." :
      "Choose the output connected to this Hub. Copy the snapshot to Timeline on the base page. It is valid for two minutes.");
    var sortie = choix("Destination"), type = choix(fr ? "Message RTCM" : "RTCM message");
    chemins.forEach(function (c) {
      sortie.add(new Option(c.mp + " · R" + c.rx + (fr ? " · sortie " : " · output ") + (c.index + 1)));
    });
    var resume = ajouter("p"), code = ajouter("textarea");
    code.readOnly = true;
    code.setAttribute("aria-label", fr ? "Relevé à copier" : "Snapshot to copy");
    code.style.cssText = "display:block;box-sizing:border-box;width:100%;min-height:7em;margin-bottom:12px";
    function afficher() {
      var c = chemins[sortie.selectedIndex], r = releve(c, c.types[type.selectedIndex]);
      function iso(ms) { return ms ? new Date(ms).toISOString() : "—"; }
      resume.textContent = (fr ? "Produit · " : "Produced · ") + iso(r.produced_ms) +
        (fr ? " / Écrit · " : " / Written · ") + iso(r.written_ms);
      code.value = JSON.stringify(r);
    }
    function changer() {
      type.replaceChildren();
      var liste = chemins[sortie.selectedIndex].types;
      liste.forEach(function (x) { type.add(new Option(String(x.type))); });
      type.selectedIndex = Math.max(0, liste.findIndex(function (x) { return x.produced && x.sent > 0; }));
      afficher();
    }
    sortie.onchange = changer;
    type.onchange = afficher;
    changer();
    var selection = ajouter("button", fr ? "Sélectionner le relevé" : "Select snapshot");
    var fermer = ajouter("button", fr ? "Fermer" : "Close");
    [selection, fermer].forEach(function (b) { b.type = "button"; b.className = "btn ghost"; b.style.minHeight = "44px"; });
    selection.onclick = function () { code.focus(); code.select(); };
    fermer.onclick = function () { volet.close(); };
    volet.onclose = function () {
      volet.remove();
      var retour = bouton.isConnected ? bouton : document.querySelector("main [data-trajet-hub]");
      if (retour) { retour.focus(); }
    };
    document.body.appendChild(volet);
    volet.showModal();
  }

  function ajouts(lg, chs, info, st, pg) {
    var t = T[lg], now = E.nb(st.now_ms) || Date.now(), o = [];
    var lignes = [];
    chs.forEach(function (p, k) {
      (Array.isArray(p.outputs) ? p.outputs : []).forEach(function (x) {
        var fr = x.freshness && typeof x.freshness === "object" ? x.freshness : null;
        var etat = enRetard(x) ? ["warn", t.enRetard] : etatSortie(lg, x);
        var txt = (x.name ? x.name + " : " : "") + String(x.label || "") + " — " + etat[1] + (x.last_error ? ". " + x.last_error : "") + (fr ? "." + t.retard(fr) : "") +
          (E.nb(x.next_retry_ms) !== null && x.state !== "connected" ? t.nouvelEssai(Math.max(0, Math.round((x.next_retry_ms - now) / 1000))) : "");
        lignes.push(E.kvl((k + 1) + " · " + (t.kinds[x.kind] || x.kind), txt));
      });
    });
    var comparaison = trajets(chs, st, pg).length ?
      E.btn(lg === "fr" ? "Comparer avec le Hub" : "Compare with Hub", "hub", "ghost", null, ' data-trajet-hub aria-haspopup="dialog"') : "";
    if (lignes.length) { o.push(E.card("cast", t.detailSorties, "", lignes.join("") + comparaison, "c6")); }
    var h = hubDe(st);
    if (h) {
      var rl = pg.relance && Array.isArray(pg.relance.links) ? pg.relance.links[0] : null;
      var r = !rl || !rl.asked_ms ? t.aucune : !rl.done ? t.relAttente : rl.ok ? t.relOk(E.heureSeconde(rl.at_ms)) : t.relErr(E.heureSeconde(rl.at_ms));
      o.push(E.card("hub", t.liaisonHub, "", E.kvl(t.adresse, h.url || "—") + E.kvl(t.etat, t.hubEtats[h.state] || String(h.state || "—")) +
        E.kvl(t.revision, E.nb(h.metadata_revision) !== null ? String(h.metadata_revision) : "—") + E.kvl(t.erreur, h.last_error || "—") +
        E.kvl(t.prochain, E.nb(h.next_try_ms) !== null ? t.dans(Math.max(0, Math.round((h.next_try_ms - now) / 1000))) : "—") + E.kvl(t.derniereRelance, r), "c6"));
      o = o.concat(cartesConseils(lg, chs, info, st));
      o.push(carteEchanges(lg, pg));
    }
    return o.length ? '<div class="g">' + o.join("") + "</div>" : "";
  }

  // Position de la base (1005 ou 1006) sur une sortie : envoyée ou non, pourquoi, et quoi faire.
  // Le verdict vient de la Station (`base_position` de /api/vigie/rtcm) ; sans lui, rien n'est déduit.
  function repriseSortie(lg, r) {
    if (!r || (r.phase !== "startup" && r.phase !== "reconnect") || typeof r.pending !== "boolean" ||
        E.nb(r.duration_ms) === null || r.duration_ms < 0) { return ""; }
    var fr = lg === "fr", duree = age(lg, r.duration_ms);
    var evenement = r.phase === "startup" ? (fr ? "le démarrage" : "startup") : (fr ? "la coupure" : "the disconnection");
    var texte = r.pending ?
      (fr ? "Première observation en attente depuis " : "Waiting for the first observation for ") + duree :
      (fr ? "Première observation écrite " : "First observation written ") + duree +
        (fr ? " après " : " after ") + evenement;
    if (r.pending) { texte += (fr ? " · depuis " : " · since ") + evenement; }
    var titre = r.phase === "startup" ? (fr ? "Démarrage" : "Startup") : (fr ? "Reprise" : "Recovery");
    return '<div data-reprise-sortie="' + r.phase + '"><dt>' + titre + "</dt><dd>" + esc(texte) + "</dd></div>";
  }

  var POSITION = {
    fr: {
      titre: "Position de la base", sep: " : ", oui: "envoyée", non: "non envoyée", attente: "en attente",
      envoi: function (n, quand) { return "Message " + n + ", dernière écriture " + quand + "."; },
      avant: function (quand) { return "Dernière écriture : " + quand + "."; },
      ilYa: function (d) { return " (il y a " + d + ")"; },
      sans: "Sans ce message, un rover ne peut pas fixer.",
      // Noms des cases du choix des messages (reglages.js) : la 1005 et la 1006 n'ont pas la même.
      cases: { 1005: "Position de la base", 1006: "Position et hauteur d’antenne" },
      cocher: function (c, n) { return "Cochez « " + c + " » (message " + n + ") pour cette sortie."; },
      cocherUne: function (a, b) { return "Cochez « " + a + " » (message 1005) ou « " + b + " » (message 1006) pour cette sortie."; },
      raisons: {
        chain_off: ["Ce récepteur est suspendu : rien ne part.", "Reprenez le récepteur dans ses réglages.", "reglages", "Ouvrir les réglages"],
        output_off: ["Cette sortie est éteinte.", "Allumez-la dans les réglages du récepteur.", "reglages", "Ouvrir les réglages"],
        output_filter: ["Le choix des messages de cette sortie ne contient pas la position de la base.", "", "messages", "Choisir les messages"],
        chain_filter: ["Le filtre du récepteur retire la position de la base avant toutes les sorties.", "Dans station.toml, partie [pipeline.filter] de ce récepteur : enlevez 1005 et 1006 de drop_types et, s’il y a une liste keep_types, ajoutez-les-y.", "", ""],
        pending: ["La position n’est pas encore écrite vers ce caster.", "Rien à faire : elle part avec la prochaine position du récepteur ou de la Station.", "", ""],
        waiting: ["Le récepteur vient de commencer à envoyer ses messages : la Station attend la première position.", "Rien à faire : elle arrive d’habitude en moins d’une minute.", "", ""],
        no_data: ["La Station n’a encore reçu aucun message RTCM du récepteur.", "Vérifiez le câble, et que le récepteur envoie bien du RTCM.", "", ""],
        not_declared: ["La position de la base n’est pas réglée dans la Station, et le récepteur ne l’envoie pas.", "Réglez la position de la base, ou activez le message 1005 dans le récepteur.", "reglages", "Régler la position"],
        source_chain: ["Ce récepteur prend ses messages d’un autre récepteur de la Station, qui ne donne pas la position en ce moment.", "Vérifiez que cet autre récepteur n’est pas suspendu et qu’il envoie ses observations, puis réglez-y la position de la base ou activez son message 1005.", "", ""],
        no_observations: ["Le récepteur envoie des messages, mais pas ses observations au format MSM : la Station ne peut pas envoyer la position.", "Vérifiez que le récepteur envoie ses observations (messages MSM).", "", ""],
        receiver_silent: ["La Station ne reçoit plus aucun message RTCM du récepteur.", "Vérifiez l’alimentation, le câble et la sortie RTCM du récepteur.", "", ""],
        not_connected: ["Le récepteur envoie ses messages, mais rien n’est écrit vers ce caster en ce moment.", "Regardez l’état de cette sortie plus haut (adresse, mot de passe, réseau).", "", ""],
        stale: ["La position n’a pas été écrite depuis plus de deux minutes, bien plus longtemps que prévu, alors que le récepteur envoie ses observations.", "Vérifiez que le récepteur envoie toujours la 1005 ou la 1006, ou réglez la position dans la Station. Si elle y est déjà réglée, redémarrez la Station : un recul de l’heure de la machine peut arrêter l’envoi.", "reglages", "Régler la position"]
      },
      inconnue: ["La Station ne donne pas la raison.", "", "", ""]
    },
    en: {
      titre: "Base position", sep: ": ", oui: "sent", non: "not sent", attente: "pending",
      envoi: function (n, quand) { return "Message " + n + ", last written " + quand + "."; },
      avant: function (quand) { return "Last written: " + quand + "."; },
      ilYa: function (d) { return " (" + d + " ago)"; },
      sans: "Without this message, a rover cannot get a fix.",
      cases: { 1005: "Base position", 1006: "Position and antenna height" },
      cocher: function (c, n) { return "Tick “" + c + "” (message " + n + ") for this output."; },
      cocherUne: function (a, b) { return "Tick “" + a + "” (message 1005) or “" + b + "” (message 1006) for this output."; },
      raisons: {
        chain_off: ["This receiver is paused: nothing is sent.", "Resume the receiver in its settings.", "reglages", "Open settings"],
        output_off: ["This output is switched off.", "Switch it on in the receiver settings.", "reglages", "Open settings"],
        output_filter: ["The message selection of this output does not include the base position.", "", "messages", "Choose messages"],
        chain_filter: ["The receiver filter removes the base position before every output.", "In station.toml, [pipeline.filter] section of this receiver: remove 1005 and 1006 from drop_types and, if there is a keep_types list, add them to it.", "", ""],
        pending: ["The position is not written to this caster yet.", "Nothing to do: it leaves with the next position from the receiver or the Station.", "", ""],
        waiting: ["The receiver has just started sending its messages: the Station is waiting for the first position.", "Nothing to do: it usually arrives within a minute.", "", ""],
        no_data: ["The Station has not received any RTCM message from the receiver yet.", "Check the cable, and that the receiver does send RTCM.", "", ""],
        not_declared: ["The base position is not set in the Station, and the receiver does not send it.", "Set the base position, or enable message 1005 in the receiver.", "reglages", "Set the position"],
        source_chain: ["This receiver takes its messages from another receiver of the Station, which is not giving the position right now.", "Check that this other receiver is not paused and sends its observations, then set the base position on it or enable its message 1005.", "", ""],
        no_observations: ["The receiver sends messages, but not its observations in MSM format: the Station cannot send the position.", "Check that the receiver sends its observations (MSM messages).", "", ""],
        receiver_silent: ["The Station no longer receives any RTCM message from the receiver.", "Check the receiver’s power, cable and RTCM output.", "", ""],
        not_connected: ["The receiver sends its messages, but nothing is being written to this caster right now.", "Look at the state of this output above (address, password, network).", "", ""],
        stale: ["The position has not been written for over two minutes, much longer than expected, while the receiver sends its observations.", "Check that the receiver still sends 1005 or 1006, or set the position in the Station. If it is already set there, restart the Station: the machine’s clock moving backwards can stop it from being sent.", "reglages", "Set the position"]
      },
      inconnue: ["The Station gives no reason.", "", "", ""]
    }
  };
  function positionBase(lg, s) {
    var t = POSITION[lg], v = s.position;
    if (!v || typeof v !== "object") { return ""; }
    var type = E.nb(v.type), age = E.nb(v.age_ms);
    // L'âge vient de la Station (horloge monotone) : l'heure de l'appareil qui lit la page ne compte pas.
    var quand = E.nb(v.last_ms) ? E.heureSeconde(v.last_ms) + (age !== null ? t.ilYa(E.duree(age / 1000)) : "") : "";
    if (v.sent === true) {
      return '<p class="position-base" data-position-base="sent">' + E.chipc("ok", t.titre + t.sep + t.oui) +
        "<span>" + esc(type ? t.envoi(type, quand || "—") : "") + "</span></p>";
    }
    var r = t.raisons[v.reason] || t.inconnue, attente = v.reason === "pending" || v.reason === "waiting";
    // Le geste nomme la case du type en cause : avec une hauteur d'antenne, c'est la 1006 qui manque.
    var geste = v.reason !== "output_filter" ? r[1] : t.cases[type] ? t.cocher(t.cases[type], type) : t.cocherUne(t.cases[1005], t.cases[1006]);
    var cible = r[2] === "messages" ? s.lien : r[2] === "reglages" ? s.reglages : "";
    return '<p class="position-base" data-position-base="' + esc(String(v.reason || "unknown")) + '">' +
      E.chipc(attente ? "warn" : "err", t.titre + t.sep + (attente ? t.attente : t.non)) +
      "<span>" + esc(r[0]) + (attente ? "" : " " + esc(t.sans)) + (quand ? " " + esc(t.avant(quand)) : "") + "</span>" + (geste ? "<span><strong>" + esc(geste) + "</strong></span>" : "") +
      (cible ? '<a class="lien-rtcm" href="' + cible + '">' + esc(r[3]) + "</a>" : "") + "</p>";
  }

  function resumeFiltres(lg, types) {
    var fr = lg === "fr", groupes = { drop: [], keep: [], pipeline: [], osnma: [] };
    var libelles = fr ? {
      drop: "Types explicitement exclus", keep: "Types hors de la sélection", pipeline: "Filtre de la chaîne", osnma: "Contrôle OSNMA"
    } : {
      drop: "Explicitly excluded types", keep: "Types outside the selection", pipeline: "Pipeline filter", osnma: "OSNMA check"
    };
    types.forEach(function (x) { if (x && Object.hasOwn(groupes, x.reason) && Number.isInteger(x.type)) { groupes[x.reason].push(x.type); } });
    var lignes = Object.keys(groupes).filter(function (k) { return groupes[k].length; }).map(function (k) {
      var valeurs = groupes[k];
      var texte = valeurs.slice(0, 12).join(", ");
      if (valeurs.length > 12) { texte += " (+" + (valeurs.length - 12) + ")"; }
      return "<li>" + esc(libelles[k] + " · " + texte) + "</li>";
    });
    if (!lignes.length) { return ""; }
    return '<div class="note-rtcm" data-filtres-rtcm><strong>' + esc(fr ? "Filtres et contrôles signalés" : "Reported filters and checks") +
      "</strong><ul>" + lignes.join("") + "</ul></div>";
  }

  function suiviRtcm(lg, d) {
    var fr = lg === "fr", bilan = d.page && d.page.rtcm;
    var titre = fr ? "Messages RTCM par sortie" : "RTCM messages by output";
    if (!bilan || !bilan.known) {
      return E.card("cast", titre, "", esc(fr ? "Suivi RTCM indisponible" : "RTCM tracking unavailable"), "c12");
    }
    var debut = bilan.since_ms ? (fr ? "Depuis le " : "Since ") + E.date(bilan.since_ms, lg) + " · " + E.heureSeconde(bilan.since_ms) : "";
    var etats = fr ? { excluded: "Exclu par la sortie", pending: "En attente", sent: "Transmis", not_produced: "Non produit", unavailable: "Indisponible" }
      : { excluded: "Excluded by output", pending: "Pending", sent: "Sent", not_produced: "Not produced", unavailable: "Unavailable" };
    var causes = fr ? { keep: "absent de la sélection", drop: "exclusion explicite", pipeline: "filtre de la chaîne", osnma: "contrôle OSNMA" }
      : { keep: "outside selection", drop: "explicit exclusion", pipeline: "pipeline filter", osnma: "OSNMA check" };
    var cartes = Vigie.sortiesRtcm(d).map(function (s) {
      var lignes = [repriseSortie(lg, s.reprise)].concat(s.types.map(function (x) {
        var preuve = x.sent > 0 && x.last_ms > 0;
        var etat = x.state === "sent" && !preuve ? "unavailable" : x.state;
        var texte = (etats[etat] || etats.unavailable) + (causes[x.reason] ? " · " + causes[x.reason] : "");
        var dernier = preuve ? x.sent + " · " + E.date(x.last_ms, lg) + " " + E.heureSeconde(x.last_ms) : "—";
        return '<div data-type="' + esc(x.type) + '"><dt>' + esc(x.type) + '</dt><dd>' + esc(texte) +
          '</dd><dd class="m">' + esc(dernier) + "</dd></div>";
      }));
      var lien = s.lien ? '<a class="lien-rtcm" href="' + s.lien + '">' + (fr ? "Messages RTCM" : "RTCM messages") + " · " + esc(s.titre) + "</a>" : "";
      return E.card("cast", s.titre, debut, positionBase(lg, s) + resumeFiltres(lg, s.types) + lien + '<p class="note-rtcm">' +
        esc(fr ? "Trames écrites par la Station et dernière écriture complète vers le caster." : "Frames written by the Station and last complete write to the caster.") +
        '</p><dl class="types-rtcm">' + lignes.join("") + "</dl>", "c6", " data-rtcm");
    });
    return cartes.join("");
  }

  function charger(api) {
    var lire = function (c) { return api(c).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); };
    return Promise.all([lire("/api/monitor"), lire("/api/hub/history"), lire("/api/vigie/rovers"), lire("/api/vigie/hub/relance"),
      echOuvert ? lire("/api/hub/exchanges?n=400") : null, lire("/api/vigie/rtcm")])
      .then(function (r) { return { monitor: r[0], hubH: r[1], rovers: r[2], relance: r[3], echanges: r[4], rtcm: r[5] }; });
  }

  function contenu(lg, d, o) {
    var t = T[lg], st = d.status || {}, pg = d.page || {}, chs = E.chaines(d, o), info = E.infos(d, o);
    var html = E.pageHead(t.titre, t.intro, E.btn(t.relancer, "retry", "ghost", null, " data-relancer")) + "\n" +
      '<div class="g">' + chemin(lg, chs, st, pg) + sorties(lg, chs, info, pg.rtcm, Object.assign({ maintenant: st.now_ms }, o)) + rovers(lg, chs, pg, o) + suiviRtcm(lg, d) + reponse(lg, st, pg, o) + "</div>\n<!-- vigie:ajouts -->\n" +
      ajouts(lg, chs, info, st, pg);
    return E.finir(html);
  }

  // ---- fenêtres
  function dlgHtml(lg, d, o) {
    var t = T[lg], h = hubDe(d.status || {}), rl = d.page && d.page.relance && Array.isArray(d.page.relance.links) ? d.page.relance.links[0] : null;
    var fermer = function (solide) { return E.btn(t.fermer, null, solide ? "solid" : "ghost", solide ? "var(--ink)" : null, " data-fermer"); };
    var diag = E.lienBtn(t.voirDiag, o.adresse("diagnostics-reseau.html"), "search", "var(--ink)");
    if (fen === "conseil" || fen === "conseil-attente") {
      var q = "<p>" + esc(t.patch(conseil.patch, conseil.mp)) + "</p><p>" + esc(t.conseilQ) + "</p>";
      var oui = fen === "conseil-attente" ? E.btn(t.conseilEnCours, "retry", "solid", "var(--ink)", " data-conseil-oui disabled") : E.btn(t.appliquer, "check", "solid", "var(--ink)", " data-conseil-oui");
      return E.fenetre(t.conseilTitre, q, E.btn(t.annuler, null, "ghost", null, " data-fermer") + oui);
    }
    if (fen === "conseil-resultat") {
      return conseil && conseil.ok ? E.resultat("ok", t.conseilOkTitre, conseil.texte, fermer(true)) : E.resultat("err", t.conseilErrTitre, conseil ? conseil.texte : "", fermer(false));
    }
    if (fen === "relancer" || fen === "attente") {
      var corps = h ? "<p>" + esc(t.dlgP1) + "</p><p>" + esc(t.dlgP2) + "</p>" : "<p>" + esc(t.dlgSansHub) + "</p>";
      var go = fen === "attente" ? E.btn(t.enCours, "retry", "solid", "var(--ink)", " data-confirmer disabled") :
        E.btn(t.relancerBtn, "retry", "solid", "var(--ink)", " data-confirmer" + (h ? "" : " disabled"));
      return E.fenetre(t.dlgTitre, corps, E.btn(t.annuler, null, "ghost", null, " data-fermer") + go);
    }
    if (envoi && envoi.erreur !== undefined) { return E.resultat("err", t.errTitre, t.refus(envoi.erreur), fermer(false) + diag); }
    if (!rl || !rl.asked_ms) { return E.resultat("warn", t.aucuneTitre, t.aucuneTxt, fermer(true)); }
    if (rl.done && rl.ok) {
      return E.resultat("ok", t.okTitre, t.okTxt(E.nb(rl.rtt_ms) !== null ? Math.round(rl.rtt_ms) : null, E.heureSeconde(rl.at_ms), E.nb(rl.revision_before), E.nb(rl.revision)), fermer(true));
    }
    var e = !rl.done ? t.delai : rl.error || (h && h.last_error) || "";
    var s = E.nb(rl.next_try_ms) !== null ? Math.max(0, Math.round((rl.next_try_ms - Date.now()) / 1000)) : null;
    return E.resultat("err", t.errTitre, t.errTxt(e, s), fermer(false) + diag);
  }

  function montrer(main, d, o) {
    var app = main && main.parentNode;
    if (!app) { return; }
    var vieux = app.querySelector(".voile");
    if (vieux) { vieux.remove(); }
    if (!fen) { return; }
    app.insertAdjacentHTML("beforeend", E.finir(dlgHtml(o.langue(), d, o)));
    var v = app.querySelector(".voile");
    var fermer = function () {
      if (/^conseil/.test(fen || "")) { conseil = null; }
      fen = null; envoi = null; clearTimeout(minuterie);
      history.replaceState(null, "", location.pathname + location.search);
      v.remove();
      var b = main.querySelector("[data-relancer]");
      if (b) { b.focus(); }
      o.rafraichir();
    };
    v.querySelectorAll("[data-fermer]").forEach(function (b) { b.addEventListener("click", fermer); });
    v.addEventListener("keydown", function (ev) { if (ev.key === "Escape" && fen !== "attente" && fen !== "conseil-attente") { fermer(); } });
    var oui = v.querySelector("[data-conseil-oui]");
    if (oui && fen === "conseil") {
      oui.addEventListener("click", function () {
        var t = T[o.langue()], c = conseil;
        fen = "conseil-attente";
        montrer(main, d, o);
        o.api("/api/advice/apply", { methode: "POST", corps: { pipeline: c.chaine, finding: c.code, patch: c.patch } }).then(function () {
          c.ok = true; c.texte = t.conseilOk; faits[c.chaine + ":" + c.code] = true;
        }, function (e) {
          c.ok = false;
          c.texte = e instanceof Vigie.Muet ? (o.langue() === "fr" ? "Station injoignable" : "Station unreachable") : e && e.statut === 401 ? t.conseilConnexion : e && e.message ? String(e.message) : "";
        }).then(function () { fen = "conseil-resultat"; montrer(main, d, o); });
      });
    }
    var go = v.querySelector("[data-confirmer]");
    if (go) {
      go.addEventListener("click", function () {
        fen = "attente"; envoi = null;
        montrer(main, d, o);
        o.api("/api/vigie/hub/relancer", { methode: "POST", corps: {} }).then(function (r) {
          envoi = { asked_ms: r && E.nb(r.asked_ms), fin: Date.now() + 15000 };
          suivre(main, d, o);
        }, function (e) {
          if (e instanceof Vigie.Muet) { envoi = { erreur: "Station injoignable" }; }
          else { envoi = { erreur: e && e.message ? String(e.message) : "" }; }
          fen = "resultat";
          history.replaceState(null, "", "#resultat");
          montrer(main, d, o);
        });
      });
    }
    var focus = v.querySelector("[data-confirmer]:not([disabled]), [data-conseil-oui]:not([disabled]), [data-fermer]");
    if (focus) { focus.focus(); }
  }

  // Attente du résultat : relecture de /api/vigie/hub/relance chaque seconde, 15 s au plus.
  function suivre(main, d, o) {
    clearTimeout(minuterie);
    o.api("/api/vigie/hub/relance").then(function (r) {
      var l = r && Array.isArray(r.links) ? r.links[0] : null;
      var fini = l && l.done && (!envoi.asked_ms || l.asked_ms === envoi.asked_ms);
      if (!fini && Date.now() < envoi.fin) { minuterie = setTimeout(function () { suivre(main, d, o); }, 1000); return; }
      d.page = d.page || {};
      d.page.relance = r;
      envoi = null;
      fen = "resultat";
      history.replaceState(null, "", "#resultat");
      montrer(main, d, o);
    }, function () {
      if (Date.now() < envoi.fin) { minuterie = setTimeout(function () { suivre(main, d, o); }, 1000); return; }
      envoi = { erreur: T[o.langue()].delai };
      fen = "resultat";
      montrer(main, d, o);
    });
  }

  function brancher(main, d, o) {
    if (!main) { return; }
    var ouvrir = main.querySelector("[data-trajet-hub]");
    if (ouvrir) {
      ouvrir.disabled = Boolean(o.muet && o.muet());
      ouvrir.onclick = function () {
        if (o.muet && o.muet()) { return; }
        var chemins = trajets(E.chaines(d, o), d.status || {}, d.page || {});
        if (chemins.length) { comparer(chemins, o.langue(), ouvrir); }
      };
    }
    var b = main.querySelector("[data-relancer]");
    if (b) {
      b.addEventListener("click", function () {
        fen = "relancer"; envoi = null;
        history.replaceState(null, "", "#relancer");
        montrer(main, d, o);
      });
    }
    // Conseils : liaison par identifiant (chaîne + code du conseil), le conseil est relu dans l'état à jour.
    main.querySelectorAll("[data-conseil]").forEach(function (bc) {
      bc.addEventListener("click", function () {
        var id = bc.getAttribute("data-conseil"), code = bc.getAttribute("data-code"), c = conseilsDe(d.status || {}, id);
        var f = c.liste.filter(function (x) { return x.code === code; })[0];
        if (!f || !f.station_patch) { o.rafraichir(); return; }
        conseil = { chaine: id, code: code, patch: f.station_patch, mp: c.mp, ok: false, texte: "" };
        fen = "conseil";
        montrer(main, d, o);
      });
    });
    var ech = main.querySelector("[data-echanges]");
    if (ech) {
      redessinerEchanges = o.rendre;
      if (viserEchanges) { VigieVue.montrer(ech); ech.scrollIntoView(); viserEchanges = false; }
      ech.addEventListener("toggle", function () {
        if (echOuvert === ech.open) { return; }
        echOuvert = ech.open;
        if (echOuvert) { o.rafraichir(); }
      });
    }
    main.querySelectorAll("[data-echange]").forEach(function (tr) {
      var basculer = function () { echLignes[tr.getAttribute("data-echange")] = tr.getAttribute("aria-expanded") !== "true"; o.rendre(); };
      tr.addEventListener("click", basculer);
      tr.addEventListener("keydown", function (ev) { if (ev.key === "Enter" || ev.key === " ") { ev.preventDefault(); basculer(); } });
    });
    montrer(main, d, o);
  }

  Vigie.page({ onglet: "accueil.html", sous: "etat-liaisons.html", titre: { fr: "Liaisons", en: "Links" }, intervalle: 5000,
    charger: charger, contenu: contenu, brancher: brancher });
})();

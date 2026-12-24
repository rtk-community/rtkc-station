// SPDX-License-Identifier: AGPL-3.0-or-later
// Conseiller en lecture seule. La Station calcule le repère de signal en C.
// Les pages réutilisent leurs relevés, sans requête ni stockage supplémentaire.
var ConseillerStation = (function () {
  "use strict";
  var rang = { critical: 0, major: 1, minor: 2, unknown: 3, info: 4 };
  var niveaux = {
    fr: ["Critique", "Majeur", "Mineur", "Inconnu", "Information"],
    en: ["Critical", "Major", "Minor", "Unknown", "Information"]
  };
  var esc = Vigie.esc;

  function analyserAntenne(p, chaine, now, lg, ajouter) {
    if (!p || p.derived || (chaine && chaine.derived)) { return; }
    function texte(fr, en) { return lg === "en" ? en : fr; }
    var diag = "diagnostics-recepteurs.html", ciel = "etat-ciel.html";
    var inconnu = texte("État électrique de l’antenne inconnu", "Antenna electrical status unknown");
    var comparer = texte("Comparer le signal par satellite et par constellation. Le niveau du signal seul ne permet pas de conclure à un défaut du câble.",
        "Compare signals by satellite and constellation. Signal strength alone cannot establish a cable fault.");
    // Même entrée que le moniteur. Une entrée de secours ne décrit pas l’antenne active.
    var unique = p.active_input === null && Array.isArray(p.inputs) && p.inputs.length === 1;
    var i = unique ? 0 : p.active_input;
    if (unique) {
        var signaler = ajouter;
        ajouter = function (code, niveau, titre, constat, action, lien) {
            var precision = texte("Rapport de l’entrée unique, aucune source de diffusion sélectionnée. ",
                "The receiver reports on its single input. No broadcast source is selected. ");
            signaler(code, niveau, titre, precision + constat, action, lien);
        };
    }
    var entree = Array.isArray(p.inputs) && Number.isInteger(i) && i >= 0 ? p.inputs[i] : null;
    if (!entree || entree.state !== "receiving") {
        ajouter("antenna", "unknown", inconnu,
            texte("Aucune entrée active en réception.", "No active input is receiving data."),
            texte("Vérifier d’abord la réception des trames dans le diagnostic du récepteur.",
                "Check incoming frames in receiver diagnostics first."), diag);
        return;
    }
    var h = entree.rx_health, date = entree.rx_health_ms;
    if (!h) {
        ajouter("antenna", "unknown", inconnu,
            texte("Aucun état électrique reçu. Un flux RTCM seul ne fournit pas cette mesure.",
                "No electrical status received. An RTCM stream alone does not provide this measurement."),
            comparer, ciel);
        return;
    }
    // ST_MON_RX_HEALTH_FRESH_MS. Écarter aussi les dates futures et la session précédente.
    if (!Number.isFinite(now) || !Number.isFinite(date) || date <= 0 || date > now || now - date >= 120000 ||
            (Number.isFinite(entree.state_since_ms) && date < entree.state_since_ms)) {
        ajouter("antenna", "unknown", inconnu,
            texte("Le dernier état matériel est ancien ou sa date ne permet pas de le valider.",
                "The last hardware report is stale or its timestamp cannot be verified."),
            texte("Attendre un nouveau relevé du récepteur avant de juger l’état de l’antenne.",
                "Wait for a new receiver report before assessing the antenna."), diag);
        return;
    }
    if (h.cpu_overload === true) {
        ajouter("overload", "major", texte("Récepteur surchargé", "Receiver overload"),
            texte("Le récepteur signale une surcharge de son processeur.", "The receiver reports excessive CPU load."),
            texte("Vérifier la cadence et les messages produits en double avant de modifier les sorties.",
                "Check the output rate and duplicate messages before changing any output."), diag);
    }
    switch (h.antenna) {
    case "short":
        ajouter("short", "critical", texte("Court-circuit ou surintensité", "Short circuit or overcurrent"),
            texte("Le récepteur signale une anomalie électrique à l’entrée antenne. Il ne localise pas le défaut.",
                "The receiver reports an electrical fault at its antenna input. It cannot locate the fault."),
            texte("Faire contrôler les connecteurs, le câble coaxial et l’antenne selon les consignes du fabricant.",
                "Have the connectors, coaxial cable and antenna checked according to the manufacturer’s instructions."), diag);
        break;
    case "open":
        ajouter("open", "critical", texte("Circuit ouvert", "Open circuit"),
            texte("Le récepteur signale un circuit ouvert à l’entrée antenne.",
                "The receiver reports an open circuit at its antenna input."),
            texte("Vérifier le raccordement de l’antenne et du coaxial, puis le répartiteur éventuel.",
                "Check the antenna and coaxial connections, then the splitter if fitted."), diag);
        break;
    case "no_current":
        if (entree.antenna_seen_ok === true) {
            ajouter("no_current", "critical", texte("Courant d’antenne disparu", "Antenna current lost"),
                texte("Le récepteur ne détecte plus de courant sur une entrée où il en avait déjà détecté.",
                    "The receiver no longer detects current on an input where it previously did."),
                texte("Vérifier si le montage a changé, puis l’alimentation de l’antenne et les raccordements du coaxial.",
                    "Check for changes to the installation, then check antenna power and coaxial connections."), diag);
        } else {
            ajouter("no_current", entree.antenna_seen_ok === false ? "info" : "unknown",
                texte("Aucun courant d’antenne détecté", "No antenna current detected"),
                texte("Cela peut être normal avec une antenne passive ou un port de répartiteur qui bloque le courant continu.",
                    "This can be normal with a passive antenna or a splitter port that blocks DC."),
                texte("Vérifier si ce port doit alimenter l’antenne avant de suspecter le câble.",
                    "Check whether this port should power the antenna before suspecting the cable."), diag);
        }
        break;
    case "ok":
        ajouter("antenna", "info", texte("État électrique normal", "Normal electrical status"),
            texte("Le récepteur ne signale aucun défaut électrique de l’antenne. L’atténuation du coaxial reste inconnue.",
                "The receiver reports no electrical antenna fault. Coaxial cable loss is still unknown."),
            texte("Consulter la force du signal par satellite.", "Check signal strength by satellite."), ciel);
        break;
    default:
        ajouter("antenna", "unknown", inconnu,
            texte("Le récepteur ne précise pas l’état électrique de l’antenne.",
                "The receiver does not specify the antenna’s electrical status."), comparer, ciel);
    }
    // UBX-MON-RF remonte le niveau maximal des blocs RF sans identifier la bande.
    if (h.jamming === 2 || h.jamming === 3) {
        var fort = h.jamming === 3;
        ajouter("jamming", fort ? "major" : "minor",
            texte("Brouillage signalé par le récepteur", "Receiver interference alert"),
            fort ? texte("Le récepteur signale un niveau élevé de brouillage.", "The receiver reports a high level of interference.")
                : texte("Le récepteur émet un avertissement de brouillage.", "The receiver reports an interference warning."),
            texte("Comparer les signaux des autres récepteurs au même moment, si possible. Cette alerte ne localise pas la source.",
                "If possible, compare signals from other receivers at the same time. This alert does not locate the source."), ciel);
    }
  }

  function analyserReseau(d, lg, ajouter) {
    var st = d.status || {}, diag = d.page && d.page.diag, net = diag && diag.network;
    var rx = "diagnostics-recepteurs.html", liaisons = "etat-liaisons.html", reseau = "diagnostics-reseau.html";
    function t(fr, en) { return lg === "en" ? en : fr; }
    function liste(a) { return Array.isArray(a) ? a : []; }
    function critique(cle) {
      return liste(net && net.checks).some(function (c) { return c && c.key === cle && c.level === "critical"; });
    }
    var date = Date.parse(diag && diag.at_utc);
    if (!Number.isFinite(date) || !Number.isFinite(st.now_ms) || date > st.now_ms || st.now_ms - date >= 120000) { net = null; }
    // Une sonde TCP peut viser le hub. Ne jamais en déduire un refus du caster.
    if (critique("interfaces")) {
      ajouter("network", "major", t("Réseau indisponible", "Network unavailable"),
        t("Le dernier bilan ne trouve aucune interface active avec une adresse.", "The last check found no active interface with an address."),
        t("Vérifiez le câble ou le Wi-Fi et l’attribution d’une adresse.", "Check the cable or Wi-Fi and address assignment."), reseau);
    } else if (critique("route")) {
      ajouter("network", "major", t("Route par défaut absente", "No default route"),
        t("Le dernier bilan ne trouve pas de sortie du réseau local.", "The last check found no route beyond the local network."),
        t("Vérifiez la passerelle du réseau.", "Check the network gateway."), reseau);
    } else if (critique("dns")) {
      ajouter("network", "major", t("Résolution DNS en échec", "DNS resolution failed"),
        t("Le dernier bilan signale un échec de résolution des noms.", "The last check reported a name resolution failure."),
        t("Vérifiez les serveurs DNS du réseau.", "Check the network DNS servers."), reseau);
    }
    var definitions = liste(d.vigie && d.vigie.pipelines);
    var physiques = definitions.filter(function (c) { return c && c.id && !c.derived && !c.neighbour; });
    liste(st.pipelines).forEach(function (p, i) {
      if (!p || p.suspended || p.unplugged) { return; }
      var ins = liste(p.inputs), sorties = liste(p.outputs);
      if (ins.some(function (e) { return e && e.state === "maintenance"; }) ||
          (ins.length && ins.every(function (e) { return e && (e.state === "absent" || e.state === "disabled"); }))) { return; }
      var derivee = p.derived || definitions.some(function (c) { return c && c.id === p.id && c.derived; });
      var numero = physiques.findIndex(function (c) { return c.id === p.id; });
      var nom = !derivee && numero >= 0 ? "R" + (numero + 1) : t("Chaîne ", "Stream ") + (i + 1);
      // Une entrée de secours muette ne suffit pas à déclarer la chaîne en défaut.
      var actives = ins.filter(function (e) { return !e || (e.state !== "disabled" && e.state !== "absent"); });
      function muette(e) {
        return e && (e.state === "silent" || e.state === "receiving") && Number.isFinite(st.now_ms) &&
          Number.isFinite(e.last_frame_ms) && st.now_ms - e.last_frame_ms > 40000;
      }
      if (!derivee && actives.some(function (e) { return e && e.state === "error"; }) &&
          actives.every(function (e) { return e && (e.state === "error" || muette(e)); })) {
        ajouter("input", "major", t("Entrée en défaut", "Input fault"),
          nom + t(" · Aucune entrée ne reçoit de données et une erreur est signalée.", " · No input is receiving data and an error is reported."),
          t("Vérifiez la liaison et les paramètres de l’entrée.", "Check the connection and input settings."), rx);
      } else if (!derivee && actives.length && actives.every(muette)) {
        ajouter("silent", "major", t("Flux interrompu", "Stream interrupted"),
          nom + t(" · Aucune trame depuis plus de 40 secondes.", " · No frames for over 40 seconds."),
          t("Vérifiez l’alimentation du récepteur et la liaison de données.", "Check receiver power and the data connection."), rx);
      }
      sorties.forEach(function (s, j) {
        if (!s || s.state === "disabled") { return; }
        // Le nom attribué à la sortie suffit. Ne pas recopier le libellé de connexion ni l’erreur brute.
        var repere = (s.name ? s.name + " · " : "") + nom + t(" · sortie ", " · output ") + (j + 1) + " · ";
        var caster = s.kind === "ntrip", locale = s.kind === "ntrip_caster" || s.kind === "tcp_server";
        if (caster && s.state === "auth_refused") {
          ajouter("caster", "major", t("Accès au caster refusé", "Caster access denied"),
            repere + t("Le caster refuse l’authentification.", "The caster rejected authentication."),
            t("Vérifiez le compte et ses droits de diffusion.", "Check the account and publishing permissions."), liaisons);
        } else if (caster && s.state === "not_found") {
          ajouter("caster", "major", t("Point de montage indisponible", "Mountpoint unavailable"),
            repere + t("Le caster ne reconnaît pas le point de montage.", "The caster did not recognise the mountpoint."),
            t("Vérifiez son nom exact et sa disponibilité auprès du caster.", "Check its exact name and availability with the caster."), liaisons);
        } else if (caster && s.state === "conflict") {
          ajouter("caster", "major", t("Conflit de diffusion", "Publishing conflict"),
            repere + t("Le caster signale un conflit.", "The caster reported a conflict."),
            t("Vérifiez si une autre source utilise ce point de montage.", "Check whether another source uses this mountpoint."), liaisons);
        } else if ((caster || locale || s.kind === "serial") && ["connected", "listening", "writing"].indexOf(s.state) >= 0 && s.freshness && s.freshness.late === true) {
          ajouter("late", "minor", t("Sortie en retard", "Output lagging"),
            repere + t("Des corrections attendent encore leur envoi.", "Corrections are waiting to be sent."),
            t("Comparez le débit sortant et la capacité de la liaison.", "Compare outgoing traffic with link capacity."), liaisons);
        } else if (s.kind === "serial" && s.state === "retry") {
          ajouter("serial", "major", t("Sortie série indisponible", "Serial output unavailable"),
            repere + t("La Station tente de rouvrir le port après un échec.", "The Station is retrying the port after a failure."),
            t("Vérifiez la présence de l’adaptateur, le port choisi et les droits d’accès.", "Check the adapter, selected port and access permissions."), liaisons);
        } else if (s.state === "error" && (s.kind === "file" || s.kind === "rinex")) {
          var format = s.kind === "file" ? "RTCM" : "RINEX";
          ajouter("recording", "major", t("Erreur d’enregistrement ", "Recording error · ") + format,
            repere + t("La Station signale une erreur sur cette sortie.", "The Station reports a problem on this output."),
            t("Vérifiez le stockage, l’espace libre et les droits d’écriture.", "Check storage, free space and write permissions."), "enregistrements.html");
        } else if (s.state === "error" && (caster || locale || s.kind === "serial")) {
          ajouter("output", "major", t("Erreur de sortie", "Output error"),
            repere + t("La Station signale une erreur de diffusion.", "The Station reported an output error."),
            t("Vérifiez le port et les réglages de cette sortie.", "Check the port and settings for this output."), liaisons);
        } else if (caster && s.state === "retry") {
          ajouter("caster", "minor", t("Nouvelle tentative vers le caster", "Retrying the caster connection"),
            repere + t("La Station tente à nouveau de se connecter.", "The Station is trying to connect again."),
            t("Comparez les tests DNS et TCP de la destination.", "Compare DNS and TCP checks for this destination."), reseau);
        }
      });
    });
  }

  function valeurs(d, lg, muet) {
    var fr = lg === "fr", liste = [], st = d.status || {};
    function t(a, b) { return fr ? a : b; }
    function ajouter(code, niveau, titre, constat, action, lien) {
      liste.push({ code: code, niveau: niveau, titre: titre, constat: constat, action: action, lien: lien });
    }
    if (muet || !Array.isArray(st.pipelines)) {
      ajouter("offline", "unknown", t("Bilan indisponible", "Assessment unavailable"),
        t("L’état courant de la Station ne peut pas être vérifié.", "The current Station status cannot be verified."),
        t("Vérifiez la liaison et attendez la prochaine lecture.", "Check the connection and wait for the next update."), "diagnostics-reseau.html");
      return liste;
    }
    var now = st.now_ms, cfg = d.vigie && d.vigie.pipelines, agents = d.agents && d.agents.diagnoses;
    var n = 0;
    (Array.isArray(cfg) ? cfg : []).forEach(function (c, k) {
      if (!c || !c.id || c.derived || c.neighbour) { return; }
      n++;
      var p = st.pipelines.find(function (x) { return x && x.id === c.id; });
      if (!p || p.derived || p.suspended) { return; }
      var nom = "R" + n + (c.label ? " · " + c.label : "");
      var ciel = k < 4 ? "etat-ciel.html#r" + (k + 1) : "diagnostics-recepteurs.html";
      var entrees = Array.isArray(p.inputs) ? p.inputs : [];
      if (entrees.some(function (e) { return e && e.state === "maintenance"; })) { return; }
      if (p.unplugged || (entrees.length && entrees.every(function (e) {
        return e && (e.state === "disabled" || e.state === "absent");
      }))) {
        if (p.unplugged || entrees.some(function (e) { return e.state === "absent"; })) {
          ajouter("unplugged", "info", nom + t(" · Récepteur débranché", " · Receiver unplugged"),
            t("La Station ne trouve plus le port configuré.", "The configured port is not available."),
            t("Si ce récepteur doit fonctionner, vérifiez le branchement et le port choisi. La réception reprendra à son retour.",
              "If this receiver should be running, check the connection and selected port. Reception will resume when it returns."),
            "diagnostics-recepteurs.html");
        }
        return;
      }
      function avis(code, niveau, titre, constat, action, lien) {
        ajouter(code, niveau, nom + " · " + titre, constat, action, lien === "etat-ciel.html" ? ciel : lien);
      }
      analyserAntenne(p, c, now, lg, avis);
      var entree = entrees[p.active_input], w = c.signal_watch;
      if (!entree || entree.state !== "receiving" || !w || !Number.isFinite(entree.last_frame_ms) ||
          entree.last_frame_ms > now || now - entree.last_frame_ms > 40000) { return; }
      if (w.state === "off") {
        avis("off", "info", t("Suivi du signal désactivé", "Signal tracking off"),
          t("Les historiques sont désactivés.", "History is disabled."),
          t("Le ciel reste consultable en direct.", "The live sky view is still available."), ciel);
        return;
      }
      var valide = Number.isFinite(now) && Number.isFinite(w.at_ms) && w.at_ms > 0 && w.at_ms <= now &&
        now - w.at_ms <= 330000 && w.input === p.active_input;
      if (w.state === "learning" && w.input === p.active_input && (valide || w.at_ms === 0)) {
        avis("learning", "info", t("Apprentissage du signal", "Learning the signal baseline"),
          t("Périodes de cinq minutes retenues", "Valid five-minute periods") + " · " + w.samples + " / 12",
          t("Laisser la réception se stabiliser. La première comparaison est possible après douze périodes.",
            "Allow reception to stabilise. The first comparison requires twelve prior periods."), ciel);
      } else if (!valide || !Number.isFinite(w.cn0) || !Number.isFinite(w.reference) ||
          !Number.isFinite(w.threshold) || !Number.isInteger(w.samples) || w.samples < 12 || !["stable", "watch", "minor", "major"].includes(w.state)) {
        avis("signal_absent", "unknown", t("Signal non comparable", "Signal cannot be compared"),
          t("Les mesures L1 récentes sont insuffisantes.", "Not enough recent L1 data."),
          t("Vérifier que quatre satellites au moins fournissent un signal L1.", "Check for at least four satellites with L1 signal."), ciel);
      } else {
        var baisse = w.state === "minor" || w.state === "major", provisoire = w.state === "watch";
        var commun = Array.isArray(agents) && agents.some(function (a) {
          return a && a.class === "diag.antenna_group" && Array.isArray(a.chains) && a.chains.includes(c.id);
        });
        var niveau = baisse ? w.state : "info";
        var titre = baisse ? t("Baisse durable du signal L1", "Sustained L1 drop") :
          provisoire ? t("Variation L1 à confirmer", "L1 change awaiting confirmation") : t("Signal L1 de référence", "L1 baseline");
        var mesure = t("Dernière période", "Last period") + " · " + w.cn0 + " dB-Hz · " +
          t("référence", "baseline") + " " + w.reference + " dB-Hz · " + t("seuil de baisse", "drop threshold") + " " + w.threshold + " dB.";
        if (baisse) {
          mesure += " " + t("Seuil atteint sur trois périodes de cinq minutes consécutives.", "Threshold reached in three consecutive five-minute periods.");
        }
        var piste = !baisse ? t("Comparer les constellations et les obstacles visibles.", "Compare constellations and visible obstructions.") :
          commun ? t("Plusieurs entrées du groupe sont concernées. Commencer par l’antenne commune, son alimentation et le répartiteur.",
            "Several inputs in the group are affected. Check the shared antenna, power and splitter first.") :
            t("Comparer le ciel des récepteurs, puis vérifier les obstacles, les connecteurs et le coaxial. La baisse seule ne localise pas la panne.",
              "Compare receiver sky views, then check obstructions, connectors and coaxial cable. The drop alone cannot locate a fault.");
        if (p.complete && p.complete.added > 0) {
          mesure += " " + t("Le ciel peut combiner les mesures de plusieurs récepteurs.",
            "The sky view may combine measurements from multiple receivers.");
          piste = t("Comparer les sources du complément avant d’attribuer cette variation à une antenne.",
            "Compare the contributing sources before attributing the change to one antenna.");
        }
        avis("signal", niveau, titre, mesure, piste, ciel);
      }
    });
    analyserReseau(d, lg, ajouter);
    if (!liste.length) {
      ajouter("empty", "unknown", t("Pas de mesure exploitable", "No usable readings"),
        t("Aucune chaîne physique évaluable.", "No physical input available for assessment."),
        t("Vérifier l’état des entrées.", "Check input status."), "diagnostics-recepteurs.html");
    }
    return liste.sort(function (a, b) { return rang[a.niveau] - rang[b.niveau]; });
  }

  function resume(d, lg, muet) {
    var a = valeurs(d, lg, muet)[0];
    if (rang[a.niveau] > 2) { return ""; }
    return '<a data-conseiller data-niveau="' + a.niveau + '" href="diagnostics.html#conseiller">' +
      '<strong>' + niveaux[lg][rang[a.niveau]] + '</strong> ' + esc(a.titre) +
      (lg === "fr" ? " · Voir les conseils" : " · View advice") + '</a>';
  }
  function bilan(d, lg, muet) {
    var fr = lg === "fr";
    var lignes = valeurs(d, lg, muet).map(function (a) {
      return '<article data-conseil="' + a.code + '" data-niveau="' + a.niveau + '">' +
        '<h3><span>' + niveaux[lg][rang[a.niveau]] + '</span> ' + esc(a.titre) + '</h3><p>' + esc(a.constat) +
        '</p><p><strong>' + (fr ? "Prochaine étape" : "Next step") + '</strong> · ' + esc(a.action) + '</p>' +
        '<a href="' + a.lien + '" aria-label="' + esc((fr ? "Voir les mesures · " : "View readings · ") + a.titre) + '">' + (fr ? "Voir les mesures" : "View readings") + '</a></article>';
    });
    return '<section id="conseiller" tabindex="-1" aria-labelledby="titre-conseiller"><h2 id="titre-conseiller">' +
      (fr ? "Diagnostic assisté" : "Assisted diagnostics") + '</h2><p>' +
      (fr ? "Analyse locale par récepteur. Les mesures électriques dépendent du matériel. La perte du câble en dB reste inconnue." :
        "Local analysis per receiver. Electrical data depends on hardware. Cable loss in dB remains unknown.") +
      '</p><div>' + lignes.join("") + '</div></section>';
  }
  return { resume: resume, bilan: bilan };
})();

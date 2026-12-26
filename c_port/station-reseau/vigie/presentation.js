// SPDX-License-Identifier: AGPL-3.0-or-later
// Mise en page avant le rapprochement du DOM. Les contrôles et les messages
// sont ceux des pages, avec leurs identifiants et leurs écouteurs habituels.
var VigieVue = (function () {
  "use strict";
  function pli(section, indice, ouvert) {
    var tete = section.firstElementChild;
    if (!tete || !tete.querySelector("h2") || tete.querySelector("button,a,input,select")) return;
    var details = document.createElement("details"), titre = document.createElement("summary");
    details.className = "pli teinte-" + (indice % 5);
    // L'indice est celui de la carte, même lorsqu'elle est affichée sans volet.
    details.dataset.volet = section.id ? "id-" + section.id : "carte-" + indice;
    details.open = ouvert;
    titre.append(tete);
    details.append(titre);
    var corps = document.createElement("div");
    corps.className = "corps-pli";
    while (section.firstChild) corps.append(section.firstChild);
    details.append(corps);
    section.classList.add("repliable");
    section.append(details);
  }
  function reponse(el, type) {
    if (el) el.classList.add("reponse", "reponse-" + type);
  }
  // Nombre de cartes du premier rang laissées en lecture directe. Les
  // formulaires des assistants et les actions en cours restent déployés.
  var directs = {
    "diagnostics.html": 2, "diagnostics-reseau.html": 2, "diagnostics-recepteurs.html": 2,
    "diagnostics-machine.html": 2, "diagnostics-journaux.html": 1, "diagnostics-acces.html": 1,
    "etat-position.html": 2, "etat-ciel.html": 2, "etat-liaisons.html": 2, "etat-journal.html": 1,
    "systeme.html": 1, "systeme-programme.html": 2, "systeme-entretien.html": 2,
    "systeme-recepteurs.html": 1, "systeme-sauvegardes.html": 2, "systeme-disques.html": 1,
    "systeme-arret.html": 1, "reglages-station.html": 1, "reglages-avance.html": 1,
    "reglages-donnees.html": 1, "osnma.html": 1, "flux.html": 2, "flux-detail.html": 1,
    "flux-dispo.html": 1, "flux-qualite.html": 1, "enregistrements.html": 2
  };
  function autres(doc, nom, entete, cartes, muet) {
    var categorie = nom.split(/[.-]/)[0];
    var autonome = nom === "connexion.html" || nom === "mise-en-route.html";
    var premiere = entete || doc.querySelector("h1");
    var couleur = muet ? "neutre" : doc.querySelector('[role=alert]:not(:empty)') ? "err" : "info";
    if (premiere) {
      reponse(premiere, couleur);
      if (["diagnostics", "flux", "enregistrements", "systeme"].includes(categorie)) premiere.classList.add("titre-" + categorie);
    }
    if (autonome) return;
    var garder = directs[nom] || (categorie === "enregistrements" ? 2 : 1);
    cartes.forEach(function (x, i) {
      var debut = i < garder || x.matches("#mots-de-passe,#conseiller") ||
        x.querySelector("dialog[open],[aria-busy=true],[role=progressbar],[role=alert]:not(:empty)");
      if (debut) {
        x.classList.add("principale");
        var suivante = cartes[i+1];
        if (!suivante || i === garder-1 && i === 0) x.classList.add("large");
      } else {
        pli(x, i, !!x.querySelector("input[autofocus], [aria-invalid=true]"));
      }
    });
  }
  function ranger(nom, lg, html, donnees, muet) {
    var modele = document.createElement("template");
    modele.innerHTML = html;
    var doc = modele.content, entete = doc.querySelector(".ph"), page = donnees.page || {};
    var cartes = Array.from(doc.querySelectorAll(".g > section.p, .g > aside.p")).filter(function (x) {
      return !x.parentElement.closest("section.p");
    });
    if (nom === "accueil.html") {
      var courbe = doc.querySelector("section.c8");
      if (courbe) {
        var liaisons = courbe.nextElementSibling;
        if (liaisons) liaisons.classList.add("liaisons");
        pli(courbe, 0, false);
        courbe.parentElement.classList.add("jour");
      }
    } else if (/^reglages(-r\d)?\.html$/.test(nom)) {
      var rx = doc.querySelector('[data-form="rx"]'), pause = doc.querySelector('[data-ra="suspendre"]');
      if (rx && pause && entete) entete.append(pause);
      reponse(entete, muet || !rx ? "neutre" : doc.querySelector("[data-modifs] span") ? "warn" : "info");
      cartes.forEach(function (x, i) {
        var label = x.querySelector("h2"), variable = x.querySelector("select[data-k]");
        var ant = x.querySelector('[data-k$="antenna"]'), haut = x.querySelector('[data-k$="antenna_height_m"]');
        if (ant && haut && label && label.nextElementSibling) {
          var hauteur = lg === "fr" ? haut.value.replace(".", ",") : haut.value.replace(",", ".");
          var valeur = [ant.value, hauteur ? "ARP " + hauteur + " m" : ""].filter(Boolean).join(" · ");
          if (valeur) label.nextElementSibling.textContent += " · " + valeur;
        }
        if (label && !label.nextElementSibling && variable) {
          var resume = document.createElement("span");
          resume.textContent = variable.tagName === "SELECT" ? (variable.selectedOptions[0] || {}).textContent || "" :
            variable.type === "text" ? variable.value : "";
          if (resume.textContent) label.after(resume);
        }
        if (x.querySelector("[data-sortie]")) x.classList.add("sorties");
        pli(x, i, !!x.querySelector('[aria-invalid="true"],[role="alert"]:not(:empty)'));
      });
    } else if (nom === "reglages-appairage.html") {
      var statut = doc.querySelector("[data-ra=relancer]") ? "err" :
        doc.querySelector("[data-ra=annuler]") ? "warn" : doc.querySelector("[data-ra=autre]") ? "ok" : "info";
      reponse(entete, muet ? "neutre" : statut);
      cartes.slice(2).forEach(function (x, i) { pli(x, i, false); });
    } else if (nom === "systeme-maj.html") {
      var o = page.online || {}, offre = doc.querySelector(".offres section");
      var etat = o.state === "failed" ? "err" : o.offer || (page.hist || {}).offer ? "info" :
        o.state === "done" || (o.state === "idle" && o.checked_ms) ? "ok" : "neutre";
      reponse(offre, muet ? "neutre" : etat);
      cartes.forEach(function (x, i) { pli(x, i, !!x.querySelector("progress,[aria-busy=true],[role=progressbar]")); });
    } else {
      autres(doc, nom || location.pathname.split("/").pop(), entete, cartes, muet);
    }
    return modele.innerHTML;
  }
  // Ce tableau ne survit pas à la page. Ni titre traduit ni saisie n'y sont conservés.
  var volets = new Map(), ancre = location.hash;
  function retenir() {
    // Une coupure remplace le contenu par le bloc grisé. Un changement de langue
    // vide même l'ancien bloc. Sauver les choix avant ces deux opérations.
    document.querySelectorAll("[data-lang] main details[data-volet]").forEach(function (x) {
      volets.set(x.dataset.volet, x.open);
    });
  }
  function montrer(el) {
    if (el && el.classList.contains("repliable")) el = el.firstElementChild;
    for (var x = el; x; x = x.parentElement) if (x.tagName === "DETAILS") x.open = true;
  }
  function rejoindre(main) {
    if (!ancre || !main) return;
    var el = document.getElementById(ancre.slice(1));
    if (!el || !main.contains(el)) return;
    ancre = "";
    montrer(el);
    // Ces deux cartes n'existent qu'une fois les données reçues. Les autres
    // destinations conservent leur propre prise de focus (retour de version…).
    if (el.id === "programme" || el.id === "materiel") {
      el.tabIndex = -1;
      el.focus({preventScroll:true});
      el.scrollIntoView({block:"start"});
    }
  }
  window.addEventListener("hashchange", function () {
    ancre = location.hash;
    // Le menu Fonctions peut encore être ouvert, notamment sur une seconde arrivée.
    queueMicrotask(function () { rejoindre(document.querySelector("[data-lang]:not([hidden]) main")); });
  });
  function brancher(main, outils) {
    if (!main) return;
    var relire = main.querySelector(".relire-station");
    if (relire) relire.addEventListener("click", outils.rafraichir);
    main.querySelectorAll("details[data-volet]").forEach(function (x) {
      if (volets.has(x.dataset.volet)) x.open = volets.get(x.dataset.volet);
      x.addEventListener("toggle", function () { volets.set(x.dataset.volet, x.open); });
    });
    rejoindre(main);
    main.querySelectorAll("[aria-invalid=true],[role=alert]:not(:empty),[role=status][data-message]:not(:empty),[role=progressbar]").forEach(montrer);
    main.addEventListener("click", function (ev) {
      var lien = ev.target.closest("a[href]");
      if (!lien || !lien.hash || lien.pathname !== location.pathname) return;
      var cible = document.getElementById(lien.hash.slice(1));
      if (cible) montrer(cible);
    });
    main.addEventListener("invalid", function (ev) { montrer(ev.target); }, true);
  }
  // L’état technique et le motif ne sont jamais repris tels quels par la page.
  function detection(lg, d) {
    var fr = lg === "fr", port = d.path || d.label || "";
    if (d.state === "added") return fr ?
      "Récepteur trouvé. La Station redémarre pour l'utiliser ; cela peut prendre jusqu'à deux minutes." :
      "Receiver found. The Station is restarting to use it; this can take up to two minutes.";
    if (d.state === "probing") return fr ? "Écoute de " + port + "… Rien n'est envoyé au récepteur." :
      "Listening on " + port + "… Nothing is sent to the receiver.";
    switch (d.reason) {
    case "nmea_only":
      return fr ? "Récepteur trouvé, mais il n'envoie que sa position. Une base a besoin des mesures des satellites." :
        "Receiver found, but it only sends its position. A base needs satellite measurements.";
    case "no_observations":
      return fr ? "Récepteur trouvé, mais il n'envoie pas de mesures de satellites." :
        "Receiver found, but it sends no satellite measurements.";
    case "nothing":
      return fr ? "Appareil branché sur " + port + ", mais aucune donnée reconnue. Si c'est un récepteur, vérifiez son alimentation ou réglez-le. Nouvel essai automatique." :
        "Device connected on " + port + ", but no recognised data. If it is a receiver, check its power or configure it. It will be tried again automatically.";
    case "busy":
      return fr ? port + " est utilisé par un autre programme." : port + " is in use by another program.";
    case "denied":
      return fr ? "La Station n'a pas le droit de lire " + port + ". Relancez l'installation." :
        "The Station is not allowed to read " + port + ". Run the installer again.";
    }
    if (d.state === "to_configure") return d.observations ?
      (fr ? "Récepteur trouvé." : "Receiver found.") : (fr ? "Récepteur sans mesures." : "No satellite measurements.");
    if (d.state === "not_gnss") return fr ? "Aucune donnée reconnue." : "No recognised data.";
    return fr ? "Vérifiez le port et son câble." : "Check the port and its cable.";
  }

  function sansRecepteur(lg, titre) {
    var fr = lg === "fr";
    return '<div class="ph" data-sans-recepteur><div><h1>' + Vigie.esc(titre) + '</h1><p>' +
      (fr ? "Aucun récepteur pour l'instant. Branchez-le en USB, ou ajoutez-le à la main."
        : "No receiver yet. Plug it in by USB, or add it manually.") +
      '</p></div><a class="repere-lien" href="reglages-station.html#ajout-recepteur">' +
      (fr ? "Ajouter à la main" : "Add manually") + '</a></div>\n<!-- vigie:ajouts -->\n';
  }
  function horsLigne(lg) {
    var textes = {fr: {
      h1Muet: "Cette page ne reçoit plus rien de la station.",
      subMuet: "La station diffuse peut-être encore : c’est le lien entre cet écran et le boîtier qui est coupé. Les valeurs plus bas sont les dernières reçues, elles ne bougent plus.",
      reessayer: "Réessayer maintenant", essaiAuto: "Nouvel essai automatique toutes les 2 secondes.",
      queFaire: "Que faire",
      faire: ["Vérifiez que cet appareil est sur le même réseau que la station (Wi-Fi ou câble).",
        "Regardez le boîtier : voyant allumé, câble réseau branché.",
        "Si le boîtier est éteint, rebranchez-le et attendez 2 minutes."],
    }, en: {
      h1Muet: "This page no longer hears from the station.",
      subMuet: "The station may still be broadcasting: it is the link between this screen and the unit that is cut. The values below are the last ones received; they no longer change.",
      reessayer: "Try again now", essaiAuto: "Automatic retry every 2 seconds.",
      queFaire: "What to do",
      faire: ["Check that this device is on the same network as the station (Wi-Fi or cable).",
        "Look at the unit: light on, network cable plugged in.",
        "If the unit is off, plug it back in and wait 2 minutes."],
    }}[lg];
    return '<section class="reponse reponse-neutre" role="alert"><h2>' + textes.h1Muet + '</h2><p>' + textes.subMuet +
      '</p><details class="types"><summary>' + textes.queFaire + '</summary><ol>' +
      textes.faire.map(function (s) { return '<li>' + s + '</li>'; }).join('') + '</ol></details><p>' + textes.essaiAuto + '</p><button type="button" class="relire-station">' +
      textes.reessayer + '</button></section>';
  }
  return { detection: detection, sansRecepteur: sansRecepteur, ranger: ranger, brancher: brancher, horsLigne: horsLigne, montrer: montrer, retenir: retenir };
})();

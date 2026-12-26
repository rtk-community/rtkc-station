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
    main.querySelectorAll("[aria-invalid=true],[role=alert]:not(:empty)").forEach(montrer);
    main.addEventListener("invalid", function (ev) { montrer(ev.target); }, true);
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
  return { ranger: ranger, brancher: brancher, horsLigne: horsLigne, montrer: montrer, retenir: retenir };
})();

// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : composants communs des pages SANS DESSIN (fenêtre du mot de passe, entretien et micrologiciel des récepteurs).
//
// Règle (16/12/2026) : ces pages n'ont pas de dessin ; elles sont composées SEULEMENT avec les
// composants, classes et gabarits des dessins de la Station, feuille vigie.css sans aucune
// modification. Chaque composant ci-dessous reprend la structure HTML d'un composant de dessin, cité
// en commentaire, avec ses attributs style recopiés tels quels (aucun style inventé, aucune classe
// nouvelle) ; couleurs en var(--…), currentColor ou transparent seulement. Le contrôle de style de
// l'essai Chromium des pages sans dessin le vérifie sur les pages rendues.
//
// Aucune valeur fictive : tout texte vient de la page, toute donnée de la Station.
/* global VIGIE_GABARITS */
var SM = (function () {
  "use strict";

  function esc(s) {
    return String(s === null || s === undefined ? "" : s).replace(/&/g, "&amp;").replace(/</g, "&lt;")
      .replace(/>/g, "&gt;").replace(/"/g, "&quot;");
  }
  function langue() { return document.documentElement.lang === "en" ? "en" : "fr"; }
  function attrs(o) {
    var s = "";
    Object.keys(o || {}).forEach(function (k) {
      var v = o[k];
      if (v === false || v === null || v === undefined) { return; }
      s += " " + k + (v === true ? "" : '="' + esc(v) + '"');
    });
    return s;
  }

  // ---- Icônes (tracés recopiés des dessins)
  var TRACES = {
    // en-têtes de panneaux
    antenne: '<path d="M12 21V11"/><circle cx="12" cy="9" r="2"/><path d="M7.5 13a6 6 0 0 1 0-8M16.500 5a6 6 0 0 1 0 8M4.500 15.500a10 10 0 0 1 0-13M19.500 2.500a10 10 0 0 1 0 13"/><path d="M8 21h8"/>', // accueil « Carte du ciel »
    position: '<circle cx="12" cy="12" r="3"/><path d="M12 2v4M12 18v4M2 12h4M18 12h4"/>', // accueil « Position »
    horloge: '<circle cx="12" cy="12" r="9"/><path d="M12 7v5l3.500 2"/>', // accueil « Dernières 24 heures »
    liaisons: '<circle cx="12" cy="12" r="3"/><circle cx="4.500" cy="5" r="1.800"/><circle cx="19.500" cy="5" r="1.800"/><circle cx="4.500" cy="19" r="1.800"/><circle cx="19.500" cy="19" r="1.800"/><path d="m6 6.300 3.700 3.500M18 6.300l-3.700 3.500M6 17.700l3.700-3.500M18 17.700l-3.700-3.500"/>', // accueil « Liaisons »
    puce: '<rect x="6" y="6" width="12" height="12" rx="2"/><path d="M9.5 2.5v3.5M14.5 2.5v3.5M9.5 18v3.5M14.5 18v3.5M2.5 9.5H6M2.5 14.5H6M18 9.5h3.5M18 14.5h3.5"/>', // accueil « Logiciel »
    cadenas: '<rect x="5" y="10.500" width="14" height="10" rx="2"/><path d="M8 10.500V8a4 4 0 0 1 8 0v2.500"/>', // diagnostics-acces « Journal des accès »
    loupe: '<circle cx="11" cy="11" r="6.500"/><path d="m20 20-4.200-4.200"/>', // diagnostics-journaux « Messages »
    reglages: '<path d="M4 7h9M17 7h3M4 17h3M11 17h9"/><circle cx="15" cy="7" r="2"/><circle cx="9" cy="17" r="2"/>', // reglages-avance « Fonctions »
    telecharger: '<path d="M12 4v11M7.500 11 12 15.500 16.500 11"/><path d="M4.500 20h15"/>', // systeme-sauvegardes « Télécharger mes réglages »
    maison: '<path d="M3 11.5 12 4l9 7.5"/><path d="M5.5 10v9.5h13V10"/><path d="M10 19.5v-5h4v5"/>', // reglages-station « Identité »
    oeil: '<path d="M2.5 12S6 5.5 12 5.5 21.5 12 21.5 12 18 18.5 12 18.5 2.5 12 2.5 12z"/><circle cx="12" cy="12" r="3"/>', // reglages-appairage « Comment ça se passe »
    boitier: '<rect x="3" y="7" width="18" height="10" rx="2"/><path d="M7 12h.01M10.500 12h.01M15 12h3"/>', // reglages-appairage « Ce que voit le hub »
    relancer: '<path d="M20 12a8 8 0 1 1-2.600-5.900"/><path d="M20 4v5h-5"/>', // etat-position « Historique de la référence »
    // états (pastilles, messages)
    ok: '<circle cx="12" cy="12" r="9"/><path d="m8 12.5 2.8 2.8L16.2 9.5"/>',
    warn: '<path d="M12 3.5 22 20H2z"/><path d="M12 10v4.5M12 17.2v.3"/>',
    err: '<path d="M8.2 3h7.6L21 8.2v7.6L15.8 21H8.2L3 15.800V8.2z"/><path d="m9 9 6 6M15 9l-6 6"/>',
    fermer: '<path d="M6 6l12 12M18 6 6 18"/>',
    plus: '<path d="M12 5v14M5 12h14"/>',
    enregistrer: '<path d="M5 4h11l3 3v13H5z"/><path d="M8 4v5h7V4M8 20v-6h8v6"/>',
    fleche: '<path d="M5 12h14M13.500 6.500 19 12l-5.500 5.500"/>'
  };
  // Icône d'en-tête de panneau (dessins : <span style="color:var(--mut);display:flex"><svg … 18 …>).
  function icone(nom, taille, trait, couleur) {
    return '<svg aria-hidden="true" width="' + taille + '" height="' + taille + '" viewBox="0 0 24 24" fill="none" stroke="' +
      (couleur || "currentColor") + '" stroke-width="' + trait + '" stroke-linecap="round" stroke-linejoin="round" style="flex:none">' +
      TRACES[nom] + "</svg>";
  }

  // ---- Textes
  // Paragraphe de panneau (accueil-alerte, « margin:0;font-size:13.500px;line-height:1.5;color:var(--ink2) »).
  function texte(t, o) { return '<p style="margin:0;font-size:13.500px;line-height:1.5;color:var(--ink2)"' + attrs(o) + ">" + t + "</p>"; }
  // Note sous des boutons (systeme-maj : « Environ 2 min, dont 40 s sans diffusion… »).
  function note(t, o) { return '<p style="margin:12px 0 0;font-size:12.5px;color:var(--mut)"' + attrs(o) + ">" + t + "</p>"; }
  // Colonne de blocs espacés (accueil : « display:flex;flex-direction:column;gap:12px »).
  function pile(html) { return '<div style="display:flex;flex-direction:column;gap:12px">' + html + "</div>"; }

  // ---- Boutons (dessins : boutons pleins et bordés de systeme-maj, accueil-injoignable,
  // systeme-place-confirmer)
  var BOUTON = "display:inline-flex;align-items:center;justify-content:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;font:600 14px 'IBM Plex Sans',sans-serif;cursor:pointer;";
  var GENRES = {
    secondaire: "background:transparent;color:var(--ink);border:1px solid var(--line)",
    principal: "background:var(--ink);color:var(--onacc);border:1px solid var(--ink)",
    accent: "background:var(--G);color:var(--onacc);border:1px solid var(--G)",
    danger: "background:var(--err);color:var(--onacc);border:1px solid var(--err)",
    attention: "background:var(--warn);color:var(--onacc);border:1px solid var(--warn)"
  };
  // Bouton inactif (reglages : <button type="button" disabled style=…cursor:not-allowed>), quel que soit
  // son genre : on voit qu'il ne répond pas.
  var INACTIF = "display:inline-flex;align-items:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;border:1px solid var(--line);background:var(--p2);color:var(--mut);font:600 14px 'IBM Plex Sans',sans-serif;cursor:not-allowed";
  function bouton(t, o) {
    o = o || {};
    var a = Object.assign({ type: o.type || "button", id: o.id, disabled: !!o.desactive }, o.attrs || {});
    return "<button" + attrs(a) + ' style="' + (o.desactive ? INACTIF : BOUTON + GENRES[o.genre || "secondaire"]) + '">' +
      (o.icone ? icone(o.icone, 16, 2) : "") + esc(t) + "</button>";
  }
  // Rangée de boutons (systeme-maj : « display:flex;gap:10px;flex-wrap:wrap »).
  function boutons(html, o) { return '<div style="display:flex;gap:10px;flex-wrap:wrap"' + attrs(o) + ">" + html + "</div>"; }

  // ---- Panneaux et en-tête de page En-tête de page (dessins : <div
  // class="ph"><div><h1>…</h1><p>…</p></div><div style=…>…</div></div>).
  function entetePage(titre, sous, droite) {
    return '<div class="ph"><div><h1>' + esc(titre) + "</h1>" + (sous ? "<p>" + sous + "</p>" : "") +
      '</div><div style="display:flex;gap:10px;flex-wrap:wrap;align-items:center">' + (droite || "") + "</div></div>";
  }
  // Panneau (systeme-maj : <section class="p c7"><div style=…><span style=…><svg/></span><h2 style=…>…</h2>
  // <span style=… méta>…</span></div>…</section>).
  function panneau(o) {
    return '<section class="p ' + (o.col || "c12") + '"' + attrs({ id: o.id, "aria-labelledby": o.id ? o.id + "-t" : null }) + ">" +
      '<div style="display:flex;align-items:center;gap:10px;margin-bottom:18px"><span style="color:var(--mut);display:flex">' +
      icone(o.icone || "reglages", 18, 1.7) + '</span><h2 style="margin:0;font-family:\'Bricolage Grotesque\',\'IBM Plex Sans\',sans-serif;font-size:18px;font-weight:600;letter-spacing:-.01em"' +
      attrs({ id: o.id ? o.id + "-t" : null }) + ">" + esc(o.titre) + "</h2>" +
      (o.meta !== undefined && o.meta !== null && o.meta !== "" ? '<span style="margin-left:auto;font-family:\'IBM Plex Mono\',ui-monospace,monospace;font-size:12px;color:var(--mut);text-align:right"' +
        attrs({ id: o.metaId }) + ">" + esc(o.meta) + "</span>" : "") +
      "</div>" + o.corps + "</section>";
  }
  function grille(html) { return '<div class="g">' + html + "</div>"; }

  // ---- Champs (dessins : <div class="fd "><label for=…>…</label><input …><span class="hint" id=…h>…</span></div>)
  function champ(o) {
    var d = o.hint ? o.id + "h" : null, ctl;
    var base = { id: o.id, "aria-describedby": d, disabled: !!o.desactive };
    if (o.options) {
      ctl = "<select" + attrs(Object.assign(base, o.attrs || {})) + ">" + o.options.map(function (x) {
        return "<option" + attrs({ value: x[0], selected: String(x[0]) === String(o.valeur) }) + ">" + esc(x[1]) + "</option>";
      }).join("") + "</select>";
    } else if (o.zone) {
      // Zone de texte : aucun dessin n'en a ; style recopié de l'étiquette en police fixe des dessins (accueil :
      // « font-family:'IBM Plex Mono'…;padding:3px 8px;border-radius:6px;background:var(--p2); border:1px solid
      // var(--line);color:var(--ink2) »). Largeur : celle de la colonne .fd.
      ctl = "<textarea" + attrs(Object.assign(base, { rows: o.lignes || 8, spellcheck: "false" }, o.attrs || {})) +
        ' style="font-family:\'IBM Plex Mono\',ui-monospace,monospace;font-size:12px;padding:3px 8px;border-radius:6px;background:var(--p2);border:1px solid var(--line);color:var(--ink2)">' +
        esc(o.valeur) + "</textarea>";
    } else {
      ctl = "<input" + attrs(Object.assign(base, { type: o.type || null, value: o.type === "file" ? null : (o.valeur === undefined ? "" : o.valeur) }, o.attrs || {})) + ">";
    }
    return '<div class="fd' + (o.mauvais ? " bad" : " ") + '"' + attrs({ id: o.boite, hidden: !!o.cache }) + '><label for="' + esc(o.id) + '">' + esc(o.label) + "</label>" + ctl +
      (o.hint ? '<span class="hint" id="' + esc(d) + '">' + o.hint + "</span>" : "") + "</div>";
  }
  // Grille de champs (dessins : <div class="fg fg2">).
  function champs(html, n, o) { return '<div class="fg' + (n ? " fg" + n : "") + '"' + attrs(o) + ">" + html + "</div>"; }

  // Interrupteur et choix (menu « Affichage » des dessins : <button type="button" class="tg"
  // aria-pressed=…><svg/><span style="flex:1;text-align:left">Titre<small>…</small></span><span class="k"
  // aria-hidden="true"></span></button>). Sert aux cases à cocher et aux choix exclusifs (groupe
  // role=radiogroup, chaque choix role=radio et aria-checked en plus de aria-pressed).
  function bascule(o) {
    var a = { type: "button", id: o.id, "aria-pressed": o.actif ? "true" : "false", disabled: !!o.desactive };
    if (o.radio) { a.role = "radio"; a["aria-checked"] = o.actif ? "true" : "false"; }
    Object.assign(a, o.attrs || {});
    return '<button class="tg"' + attrs(a) + ">" + icone(o.icone || "reglages", 18, 1.7) +
      '<span style="flex:1;text-align:left">' + esc(o.titre) + (o.petit ? "<small>" + esc(o.petit) + "</small>" : "") +
      '</span><span class="k" aria-hidden="true"></span></button>';
  }
  // Groupe de choix (menu « Affichage » : <div class="mrow"><span class="ml">…</span>…</div>).
  function choix(etiquette, html, id) {
    return '<div class="mrow"><span class="ml" id="' + esc(id) + '-l">' + esc(etiquette) + '</span><div role="radiogroup" aria-labelledby="' +
      esc(id) + '-l" style="display:flex;flex-direction:column;gap:8px">' + html + "</div></div>";
  }

  // ---- États
  var PASTILLE = {
    ok: "display:inline-flex;align-items:center;gap:6px;padding:4px 10px 4px 7px;border-radius:999px;border:1px solid color-mix(in srgb,var(--ok) 33%,transparent);background:color-mix(in srgb,var(--ok) 10%,transparent);color:var(--okt);font-size:12.500px;font-weight:600;white-space:nowrap",
    warn: "display:inline-flex;align-items:center;gap:6px;padding:4px 10px 4px 7px;border-radius:999px;border:1px solid color-mix(in srgb,var(--warn) 33%,transparent);background:color-mix(in srgb,var(--warn) 10%,transparent);color:var(--warnt);font-size:12.500px;font-weight:600;white-space:nowrap",
    err: "display:inline-flex;align-items:center;gap:6px;padding:4px 10px 4px 7px;border-radius:999px;border:1px solid color-mix(in srgb,var(--err) 33%,transparent);background:color-mix(in srgb,var(--err) 10%,transparent);color:var(--errt);font-size:12.500px;font-weight:600;white-space:nowrap",
    info: "display:inline-flex;align-items:center;gap:6px;padding:4px 10px 4px 7px;border-radius:999px;border:1px solid color-mix(in srgb,var(--ink2) 33%,transparent);background:color-mix(in srgb,var(--ink2) 10%,transparent);color:var(--ink2);font-size:12.500px;font-weight:600;white-space:nowrap"
  };
  var PICONE = { ok: ["ok", "var(--ok)"], warn: ["warn", "var(--warn)"], err: ["err", "var(--err)"], info: ["horloge", "var(--ink2)"] };
  // Pastille d'état (systeme-maj « Réussie », accueil-injoignable : pastille neutre).
  function pastille(genre, t, o) {
    var i = PICONE[genre] || PICONE.info;
    return '<span style="' + (PASTILLE[genre] || PASTILLE.info) + '"' + attrs(o) + ">" + icone(i[0], 14, 2, i[1]) + esc(t) + "</span>";
  }
  // Message : avertissement ou erreur (accueil-alerte, accueil-panne : encadré coloré, icône, titre,
  // texte) ; réussite ou information (pastille d'état suivie d'un paragraphe, comme les cartes de
  // l'accueil). `corps` : balisage en plus (liste, boutons).
  function message(genre, titre, t, corps) {
    if (!genre && !titre && !t) { return ""; }
    if (genre === "warn" || genre === "err") {
      return '<div style="display:flex;gap:14px;padding:16px;border-radius:12px;background:color-mix(in srgb,var(--' + genre +
        ') 8%,transparent);border:1px solid color-mix(in srgb,var(--' + genre + ') 35%,transparent)"><span style="color:var(--' + genre +
        't);display:flex;padding-top:1px">' + icone(genre, 22, 1.9, "var(--" + genre + ")") +
        '</span><div style="flex:1;min-width:0;display:flex;flex-direction:column;gap:8px">' +
        (titre ? '<h3 style="margin:0;font-size:15.500px;font-weight:600">' + esc(titre) + "</h3>" : "") +
        (t ? '<p style="margin:0;font-size:14px;line-height:1.55;color:var(--ink2)">' + t + "</p>" : "") + (corps || "") + "</div></div>";
    }
    return '<div style="display:flex;flex-direction:column;gap:8px">' + (titre ? "<div>" + pastille(genre || "info", titre) + "</div>" : "") +
      (t ? texte(t) : "") + (corps || "") + "</div>";
  }

  // Lignes clé · valeur (accueil, panneau « Position » : une ligne bordée par valeur).
  function kv(lignes) {
    return "<div>" + lignes.filter(Boolean).map(function (l) {
      return '<div style="display:flex;justify-content:space-between;gap:12px;align-items:baseline;padding:9px 0;border-top:1px solid var(--line)"><span style="font-size:13px;color:var(--mut)">' +
        esc(l[0]) + "</span><span style=\"font-family:'IBM Plex Mono',ui-monospace,monospace;font-size:13.500px;color:var(--ink);text-align:right\">" + esc(l[1]) + "</span></div>";
    }).join("") + "</div>";
  }
  // Tableau (systeme-programme : <div class="tbl"><table style="min-width:560px"><thead>…).
  // Colonnes en police fixe : cellule <td class="m">.
  function tableau(tetes, lignes, mono) {
    return '<div class="tbl"><table style="min-width:520px"><thead><tr>' + tetes.map(function (t) { return "<th>" + esc(t) + "</th>"; }).join("") +
      "</tr></thead><tbody>" + lignes.map(function (l) {
        return "<tr>" + l.map(function (c, k) { return (mono && mono[k] ? '<td class="m">' : "<td>") + c + "</td>"; }).join("") + "</tr>";
      }).join("") + "</tbody></table></div>";
  }
  // Lignes en police fixe (diagnostics-journaux : <div style="overflow-x:auto"><div style=… ligne>…).
  function lignesCode(lignes) {
    return '<div style="overflow-x:auto">' + lignes.map(function (l) {
      return "<div style=\"display:flex;gap:14px;padding:7px 0;border-top:1px solid var(--line);font-family:'IBM Plex Mono',ui-monospace,monospace;font-size:12.5px;white-space:nowrap\">" +
        (l.etat ? '<span style="color:var(--mut);font-weight:600;flex:0 0 46px">' + esc(l.etat) + "</span>" : "") +
        '<span style="color:var(--ink)">' + esc(l.texte) + "</span>" + (l.suite ? '<span style="color:var(--mut)">' + esc(l.suite) + "</span>" : "") + "</div>";
    }).join("") + "</div>";
  }
  // Étapes (reglages-appairage : liste ordonnée, rond numéroté, texte annoncé aux lecteurs d'écran).
  // L'étape en cours garde le rond sans fond (le rond teinté du dessin n'atteint que 4,45:1 de
  // contraste) ; elle se distingue par son texte en gras et aria-current.
  function etapes(aria, liste, courant, sr) {
    return '<ol aria-label="' + esc(aria) + '" style="list-style:none;margin:0;padding:0">' + liste.map(function (t, k) {
      var fait = k < courant, cours = k === courant;
      var rond = fait ? "width:28px;height:28px;border-radius:50%;flex:none;display:flex;align-items:center;justify-content:center;border:1.5px solid var(--ok);background:color-mix(in srgb,var(--ok) 12%,transparent);color:var(--okt)"
          : "width:28px;height:28px;border-radius:50%;flex:none;display:flex;align-items:center;justify-content:center;border:1.5px solid var(--mut);background:transparent;color:var(--mut)";
      return '<li style="display:flex;gap:12px;align-items:center;padding:8px 0"' + (cours ? ' aria-current="step"' : "") +
        '><span style="position:absolute;left:-9999px">' + esc(fait ? sr[0] : cours ? sr[1] : sr[2]) + '</span><span style="' + rond + '">' +
        (fait ? icone("ok", 16, 2) : '<span style="font:600 12px \'IBM Plex Mono\',ui-monospace,monospace">' + (k + 1) + "</span>") + "</span>" +
        '<span style="' + (cours ? "flex:1;font-size:14px;color:var(--ink);font-weight:600" : fait ? "flex:1;font-size:14px;color:var(--ink);font-weight:400" : "flex:1;font-size:14px;color:var(--ink2);font-weight:400") +
        '">' + esc(t) + "</span></li>";
    }).join("") + "</ol>";
  }
  // Barre d'avancement : petit graphique SVG fait main comme ceux des dessins (largeur en attribut
  // du dessin, couleurs en var(--…)).
  function barre(fraction, aria) {
    var w = Math.max(0, Math.min(100, Math.round((fraction || 0) * 100)));
    return '<svg role="img" aria-label="' + esc(aria) + '" width="100%" height="8" viewBox="0 0 100 8" preserveAspectRatio="none" style="flex:none">' +
      '<rect x="0" y="0" width="100" height="8" rx="4" style="fill:var(--p2);stroke:var(--line)"/><rect x="0" y="0" width="' + w +
      '" height="8" rx="4" style="fill:var(--G)"/></svg>';
  }

  // Fenêtre (systeme-place-confirmer, etat-liaison-relancer : <div class="voile"><div class="dlg"
  // role="dialog" aria-modal="true" aria-labelledby=…><h2 id=…>…</h2><p>…</p>…<div class="pied">…</div></div></div>).
  function dialogue(o) {
    return '<div class="voile"' + attrs({ id: o.id }) + '><div class="dlg" role="' + (o.alerte ? "alertdialog" : "dialog") +
      '" aria-modal="true" aria-labelledby="' + esc(o.id) + '-t"><h2 id="' + esc(o.id) + '-t">' + esc(o.titre) + "</h2>" +
      (o.texte ? "<p>" + o.texte + "</p>" : "") + (o.corps || "") + '<div class="pied">' + (o.boutons || "") + "</div></div></div>";
  }
  // Confirmation dans une fenêtre (remplace confirm() de l'ancien écran) : vrai si confirmé.
  function confirmer(racine, o) {
    return new Promise(function (resolve) {
      var x = document.createElement("div");
      x.innerHTML = dialogue({ id: "sm-confirmer", titre: o.titre, texte: esc(o.texte), alerte: true,
        boutons: bouton(o.non, { attrs: { "data-non": "" } }) + bouton(o.oui, { genre: o.genre || "principal", attrs: { "data-oui": "" } }) });
      var v = x.firstChild;
      racine.appendChild(v);
      var avant = document.activeElement;
      var fin = function (r) {
        document.removeEventListener("keydown", echap, true); document.removeEventListener("vigie:rendu", perdu);
        v.remove(); if (avant && avant.focus && document.contains(avant)) { avant.focus(); } resolve(r);
      };
      var echap = function (ev) { if (ev.key === "Escape") { ev.stopPropagation(); fin(false); } piege(ev, v); };
      // Page réécrite (changement de langue) : rien n'est confirmé.
      var perdu = function () { if (!document.contains(v)) { fin(false); } };
      document.addEventListener("keydown", echap, true);
      document.addEventListener("vigie:rendu", perdu);
      v.querySelector("[data-non]").addEventListener("click", function () { fin(false); });
      v.querySelector("[data-oui]").addEventListener("click", function () { fin(true); });
      v.querySelector("[data-oui]").focus();
    });
  }
  // Tabulation gardée dans la fenêtre ouverte.
  function piege(ev, v) {
    if (ev.key !== "Tab") { return; }
    var f = Array.prototype.filter.call(v.querySelectorAll("button,input,select,textarea,a[href]"), function (e) { return !e.disabled && e.getClientRects().length; });
    if (!f.length) { return; }
    if (ev.shiftKey && document.activeElement === f[0]) { ev.preventDefault(); f[f.length - 1].focus(); }
    else if (!ev.shiftKey && document.activeElement === f[f.length - 1]) { ev.preventDefault(); f[0].focus(); }
  }

  // ---- Appels à la Station (corps et erreurs JSON de la Station : {error, code, retryable})
  function Refus(statut, corps) {
    this.statut = statut; this.code = corps && corps.code; this.corps = corps;
    this.message = (corps && corps.error) || (statut === 413 ? TXT[langue()].tropGros : "HTTP " + statut);
  }
  var etatAutonome = null;
  function brut(chemin, o) {
    o = o || {};
    var h = { accept: "application/json" };
    if (o.corps !== undefined) { h["content-type"] = "application/json"; }
    Object.assign(h, o.entetes || {});
    return fetch(chemin, { method: o.methode || "GET", credentials: "same-origin", cache: "no-store", headers: h,
      body: o.brut !== undefined ? o.brut : o.corps !== undefined ? JSON.stringify(o.corps) : undefined })
      .then(function (r) {
        if (etatAutonome) etatAutonome(true);
        return r.text().then(function (t) {
          var j = null;
          try { j = t ? JSON.parse(t) : null; } catch (e) { j = null; }
          if (!r.ok) { throw new Refus(r.status, j); }
          return j;
        });
      }, function () {
        if (etatAutonome) etatAutonome(false);
        throw new Refus(0, { error: TXT[langue()].injoignable });
      });
  }
  // Une écriture refusée faute de connexion (401 login_required, login_setup_required, session_required
  // pour un geste protégé) ouvre la fenêtre du mot de passe, puis est renvoyée une fois connecté.
  function api(chemin, o) {
    return brut(chemin, o).catch(function (e) {
      if (e.statut === 401 && (e.code === "login_required" || e.code === "login_setup_required" || e.code === "session_required") && document.body) {
        return connexion("login", Object.assign({ geste: e.code === "session_required" }, o && o.fenetre)).then(function (ok) {
          if (!ok) { throw e; }
          return brut(chemin, o);
        });
      }
      throw e;
    });
  }

  // ---- Textes communs (fenêtre du mot de passe, coquille autonome)
  var TXT = {
    fr: {
      injoignable: "station injoignable",
      tropGros: "envoi refusé : fichier trop volumineux, ou session terminée (rechargez la page et connectez-vous de nouveau)",
      loginT: "Se connecter à la station",
      loginX: "Mot de passe de la station : il n'est demandé qu'une fois sur cet appareil, jusqu'à « Se déconnecter » (en haut à droite).",
      setupT: "Choisir un mot de passe",
      setupX: "Ce mot de passe permettra de vous connecter à la station.",
      gesteX: "Cette action est protégée. Entrez le mot de passe de la station : il n'est demandé qu'une fois sur cet appareil.",
      gesteSetupX: "Cette action est protégée. Choisissez maintenant le mot de passe de la station : l'action reprend ensuite toute seule, et l'accueil reste libre sur votre réseau.",
      resetT: "Nouveau mot de passe de la station",
      resetX: "Lien à usage unique, valable 30 minutes. Tous les appareils connectés seront déconnectés.",
      codes: {
        origine_locale: "Accès à distance : choisissez d'abord un mot de passe depuis le réseau local",
        login_locked: "Trop d'essais. Attendez un peu, puis réessayez.",
        setup_proof_required: "Retapez aussi un mot de passe déjà enregistré dans la station.",
        setup_proof_refused: "Ce n'est aucun des mots de passe enregistrés dans la station. Vérifiez, ou passez par la machine de la station."
      },
      mdp: "Mot de passe", mdpStation: "Mot de passe de la station", mdp2: "Mot de passe, encore",
      mdpNouveau: "Nouveau mot de passe (8 caractères au moins)", huit: "8 caractères au moins.",
      plusTard: "Plus tard", annuler: "Annuler", enregistrer: "Enregistrer et se connecter", entrer: "Se connecter",
      remplacer: "Remplacer le mot de passe", differents: "Les deux mots de passe diffèrent.",
      oublie: "Mot de passe oublié ?", refuse: "Connexion refusée", refuseX: "Refusé",
      machine: "Sur la machine de la station (toujours possible) : « sudo rtkc-station --reset-password ». La commande demande le nouveau mot de passe, ou en génère un et l'affiche une fois ; tous les appareils sont déconnectés. Avec Docker : « docker exec -it <conteneur> rtkc-station --reset-password », puis « docker restart <conteneur> ».",
      courriel: "Par courriel : un lien valable 30 minutes, à usage unique, envoyé à l'adresse des alertes de la station.",
      courrielBtn: "Recevoir le lien par courriel",
      sansCourriel: "Le courriel des alertes n'est pas réglé : seule la voie de la machine est possible.",
      sansPreuve: "Je n'en connais aucun",
      fermer: "Fermer", affichage: "Affichage"
    },
    en: {
      injoignable: "station unreachable",
      tropGros: "upload refused: file too large, or session ended (reload the page and sign in again)",
      loginT: "Sign in to the station",
      loginX: "Station password: it is only asked once on this device, until \"Sign out\" (top right).",
      setupT: "Choose a password",
      setupX: "Use this password to sign in to the station.",
      gesteX: "This action is protected. Enter the station password: it is only asked once on this device.",
      gesteSetupX: "This action is protected. Choose the station password now: the action then continues on its own, and the home page stays open on your network.",
      resetT: "New station password",
      resetX: "Single-use link, valid for 30 minutes. All signed-in devices will be signed out.",
      codes: {
        origine_locale: "Remote access: choose a password on the local network first",
        login_locked: "Too many attempts. Wait a little, then try again.",
        setup_proof_required: "Also retype a password already saved in the station.",
        setup_proof_refused: "This is none of the passwords saved in the station. Check it, or use the station machine."
      },
      mdp: "Password", mdpStation: "Station password", mdp2: "Password, again",
      mdpNouveau: "New password (at least 8 characters)", huit: "At least 8 characters.",
      plusTard: "Later", annuler: "Cancel", enregistrer: "Save and sign in", entrer: "Sign in",
      remplacer: "Replace the password", differents: "The two passwords differ.",
      oublie: "Forgot the password?", refuse: "Sign-in refused", refuseX: "Refused",
      machine: "On the station machine (always possible): \"sudo rtkc-station --reset-password\". The command asks for the new password, or generates one and shows it once; all devices are signed out. With Docker: \"docker exec -it <container> rtkc-station --reset-password\", then \"docker restart <container>\".",
      courriel: "By email: a link valid for 30 minutes, single use, sent to the station's alert address.",
      courrielBtn: "Receive the link by email",
      sansCourriel: "The alert email is not set: only the machine route is possible.",
      sansPreuve: "I do not know any of them",
      fermer: "Close", affichage: "Display"
    }
  };

  // ---- Fenêtre du mot de passe : connexion, nouveau mot de passe
  // par le lien reçu par courriel. Routes : GET /api/login, POST /api/login,
  // /api/login/setup, /api/login/forgot, /api/login/reset (session et hachage de la Station).
  var enCours = null;
  function connexion(genre, o) {
    if (enCours) { return enCours; }
    o = o || {};
    enCours = new Promise(function (resolve) {
      var x = TXT[langue()], etat = { genre: genre, login: null, oubli: genre === "login" && !!o.oubli, msg: "", msgGenre: "err", occupe: false };
      var hote = document.createElement("div");
      function placer() { (document.querySelector("[data-lang]:not([hidden]) > .app") || document.body).appendChild(hote); }
      placer();
      var avant = document.activeElement;
      // La page est réécrite (changement de langue) : la fenêtre revient, dans la nouvelle langue.
      function revenir() { if (!document.contains(hote)) { x = TXT[langue()]; placer(); dessiner(); } }
      document.addEventListener("vigie:rendu", revenir);
      function fin(ok) {
        document.removeEventListener("vigie:rendu", revenir);
        window.removeEventListener("keydown", clavier, true);
        hote.remove(); enCours = null;
        if (avant && avant.focus && document.contains(avant)) { avant.focus(); }
        resolve(ok);
        if (ok) { document.dispatchEvent(new CustomEvent("vigie:connecte")); }
      }
      function corps() {
        var g = etat.genre, h = "";
        if (g === "reset" || g === "setup") {
          var pr = g === "setup" ? Vigie.preuves(etat.login, langue()) : null;
          if (pr) {
            h += '<p id="sm-preuve-x" style="margin-top:16px">' + esc(pr.texte) + "</p>" + (pr.saisie ? champs(champ({ id: "sm-preuve", label: Vigie.preuveLibelle(langue()), type: "password",
              attrs: { autocomplete: "off", required: true, "aria-describedby": "sm-preuve-x" } }), 0, { style: "margin-top:12px" }) : "") +
              '<details style="margin-top:12px"' + (pr.saisie ? "" : " open") + "><summary>" + esc(x.sansPreuve) + "</summary><p>" + esc(x.machine) + "</p></details>";
          }
          h += champs(champ({ id: "sm-mdp1", label: x.mdpNouveau, type: "password", hint: x.huit,
            attrs: { autocomplete: "new-password", minlength: "8", required: true } }) +
            champ({ id: "sm-mdp2", label: x.mdp2, type: "password", attrs: { autocomplete: "new-password", minlength: "8", required: true } }), 0, { style: "margin-top:16px" });
        } else {
          h += champs(champ({ id: "sm-mdp1", label: x.mdpStation, type: "password", attrs: { autocomplete: "current-password", required: true } }), 0, { style: "margin-top:16px" });
          h += '<div style="margin-top:16px">' + bouton(x.oublie, { id: "sm-oubli", attrs: { "aria-expanded": etat.oubli ? "true" : "false", "aria-controls": "sm-oubli-z" } }) + "</div>";
          if (etat.oubli) {
            var l = etat.login;
            h += '<div id="sm-oubli-z" style="display:flex;flex-direction:column;gap:12px">' + "<p>" + esc(x.machine) + "</p>" +
              (l && l.forgot_email ? "<p>" + esc(x.courriel) + "</p>" + boutons(bouton(x.courrielBtn, { id: "sm-courriel" }))
                : "<p>" + esc(x.sansCourriel) + "</p>") + "</div>";
          }
        }
        h += '<div role="alert" id="sm-msg" style="margin-top:16px">' + (etat.msg ? message(etat.msgGenre, etat.msgGenre === "err" ? (g === "login" ? x.refuse : x.refuseX) : "", esc(etat.msg)) : "") + "</div>";
        return h;
      }
      function dessiner() {
        var g = etat.genre;
        var titre = g === "reset" ? x.resetT : g === "setup" ? x.setupT : x.loginT;
        var t = g === "reset" ? x.resetX : g === "setup" ? (o.geste ? x.gesteSetupX : x.setupX) : o.geste ? x.gesteX : x.loginX;
        var b = (g === "reset" ? "" : bouton(x.annuler, { id: "sm-plus-tard" })) +
          bouton(g === "reset" ? x.remplacer : g === "setup" ? x.enregistrer : x.entrer, { genre: "principal", type: "submit", id: "sm-go", desactive: etat.occupe });
        var focus = document.activeElement && hote.contains(document.activeElement) ? document.activeElement.id : "sm-preuve";
        var vals = {};
        ["sm-preuve", "sm-mdp1", "sm-mdp2"].forEach(function (i) { var e = document.getElementById(i); if (e) { vals[i] = e.value; } });
        hote.innerHTML = '<form id="sm-connexion" novalidate>' + dialogue({ id: "sm-dlg", titre: titre, texte: esc(t), corps: corps(), boutons: b }) + "</form>";
        Object.keys(vals).forEach(function (i) { var e = document.getElementById(i); if (e) { e.value = vals[i]; } });
        var f = document.getElementById(focus) || document.getElementById("sm-mdp1");
        if (f) { f.focus(); }
        brancher();
      }
      function envoyer() {
        var g = etat.genre, p1 = document.getElementById("sm-mdp1").value, e2 = document.getElementById("sm-mdp2");
        var ep = document.getElementById("sm-preuve"), preuve = ep ? ep.value : null;
        if (e2 && p1 !== e2.value) { etat.msg = x.differents; etat.msgGenre = "err"; dessiner(); return; }
        etat.occupe = true; etat.msg = ""; dessiner();
        var chemin = g === "reset" ? "/api/login/reset" : g === "setup" ? "/api/login/setup" : "/api/login";
        var c = g === "reset" ? { token: o.jeton, password: p1 } : { password: p1 };
        if (g === "setup" && preuve !== null) { c.proof = preuve; }
        brut(chemin, { methode: "POST", corps: c }).then(function () {
          if (g === "reset") { history.replaceState(null, "", location.pathname + location.search); }
          fin(true);
        }, function (e) {
          etat.occupe = false; etat.msg = x.codes[e.code] || e.message; etat.msgGenre = "err";
          if (e.code === "login_exists") { etat.genre = "login"; }
          // Premier mot de passe demandé, ou secrets apparus depuis : relire ce qu'il faut saisir.
          if (e.code === "login_setup_required" || e.code === "setup_proof_required") {
            brut("/api/login").then(function (l) { etat.login = l; if (l.setup_allowed) { etat.genre = "setup"; } }, function () { /* message affiché */ }).then(dessiner);
            return;
          }
          dessiner();
        });
      }
      function brancher() {
        document.getElementById("sm-connexion").addEventListener("submit", function (ev) { ev.preventDefault(); envoyer(); });
        var pt = document.getElementById("sm-plus-tard");
        if (pt) { pt.addEventListener("click", function () { fin(false); }); }
        var ob = document.getElementById("sm-oubli");
        if (ob) { ob.addEventListener("click", function () { etat.oubli = !etat.oubli; dessiner(); document.getElementById("sm-oubli").focus(); }); }
        var co = document.getElementById("sm-courriel");
        if (co) {
          co.addEventListener("click", function () {
            co.disabled = true;
            brut("/api/login/forgot", { methode: "POST", corps: {} }).then(function (r) {
              etat.msg = (r && r.message) || ""; etat.msgGenre = "info"; dessiner();
            }, function (e) { etat.msg = e.message; etat.msgGenre = "err"; dessiner(); });
          });
        }
      }
      function clavier(ev) {
        if (ev.key === "Escape" && etat.genre !== "reset") { ev.stopPropagation(); ev.preventDefault(); fin(false); return; }
        var v = document.getElementById("sm-dlg");
        if (v) { piege(ev, v); }
      }
      // Sur window : Échap ferme cette fenêtre seule, pas celle qui est dessous avec sa saisie.
      window.addEventListener("keydown", clavier, true);
      brut("/api/login").then(function (l) { etat.login = l; }, function () { etat.login = null; }).then(function () {
        if (etat.login && etat.login.remote_blocked && genre !== "reset") {
          fin(false); location.assign("connexion.html"); return;
        }
        // Aucun mot de passe choisi : le choisir tout de suite, au lieu d'en demander un qui n'existe pas.
        if (etat.genre === "login" && etat.login && etat.login.setup_allowed) { etat.genre = "setup"; }
        dessiner();
      });
    });
    return enCours;
  }

  // ---- Coquille des pages autonomes (sans onglets : fenêtre du mot de
  // passe) : en-tête du dessin (marque, nom, heure, bouton « Affichage ») et panneau « Affichage »
  // tirés de gabarits.js ; contenu écrit dans le bloc de la langue affichée ; réécrit au changement de
  // langue.
  function deux(n) { return String(n).padStart(2, "0"); }
  function horloge(d, lg) {
    var p = {};
    new Intl.DateTimeFormat(lg === "en" ? "en-GB" : "fr-FR", { weekday: "short", day: "numeric", month: "short", year: "numeric" })
      .formatToParts(d).forEach(function (q) { p[q.type] = q.value; });
    var mois = lg === "en" ? String(p.month).slice(0, 3) : p.month;
    return p.weekday + " " + p.day + " " + mois + " " + p.year + " · " + deux(d.getHours()) + ":" + deux(d.getMinutes());
  }
  function blocVisible() {
    var b = document.querySelectorAll("[data-lang]");
    for (var i = 0; i < b.length; i++) { if (!b[i].hidden) { return b[i]; } }
    return null;
  }
  function autonome(def) {
    var G = VIGIE_GABARITS, dernierReleve, attente = false, prochain;
    // Vérifier uniquement la lecture de l'état. Ne jamais répéter une écriture.
    function verifier() {
      clearTimeout(prochain);
      brut("/api/status").catch(function () {});
    }
    function signaler() {
      var main = document.querySelector("[data-lang]:not([hidden]) main");
      if (!main || typeof VigieVue === "undefined") return;
      var ancien = main.querySelector(".coupure");
      if (ancien) ancien.remove();
      main.classList.toggle("valeurs-anciennes", attente);
      if (!attente) return;
      var lg = langue(), avis = document.createElement("div");
      avis.className = "coupure";
      avis.innerHTML = VigieVue.horsLigne(lg);
      if (dernierReleve) {
        var ligne = document.createElement("p");
        ligne.className = "stalebar";
        ligne.textContent = (lg === "fr" ? "Dernières valeurs reçues à " : "Last values received at ") +
          dernierReleve.toLocaleTimeString(lg === "fr" ? "fr-FR" : "en-GB");
        avis.append(ligne);
      }
      avis.querySelector("button").addEventListener("click", verifier);
      main.prepend(avis);
    }
    etatAutonome = function (ok) {
      if (ok) dernierReleve = new Date();
      clearTimeout(prochain);
      if (!ok) prochain = setTimeout(verifier, 2000);
      if (attente === !ok) return;
      attente = !ok;
      signaler();
    };
    window.addEventListener("offline", function () { etatAutonome(false); });
    window.addEventListener("online", verifier);
    function rendre() {
      var lg = langue(), vis = blocVisible();
      if (!vis) { return; }
      var actif = document.activeElement && document.activeElement.id;
      document.querySelectorAll("[data-lang] > .app").forEach(function (app) {
        if (app.parentNode !== vis) { app.innerHTML = ""; return; }
        var e = G[lg].entete.replace(/\{\{([A-Z_]+)\}\}/g, function (m, k) {
          return { NOM: esc(def.nom(lg)), CODE: "", HEURE: esc(horloge(new Date(), lg)), ALERTES_ARIA: "", PASTILLE: "" }[k] || "";
        });
        var contenu = def.contenu(lg);
        if (typeof VigieVue !== "undefined") {
          app.classList.add("station", "autonome");
          contenu = VigieVue.ranger(location.pathname.split("/").pop(), lg, contenu, {}, false);
        }
        app.innerHTML = e + G[lg].menu + '\n<main class="main wrap">\n' + contenu + "\n</main>";
        // Page autonome : ni alertes ni compte (la Station n'est pas encore en service, ou pas connecté) ;
        // le code court est vide.
        var b = app.querySelectorAll(".bar > div:last-child > button");
        if (b[2]) { b[2].remove(); }
        if (b[1]) { b[1].remove(); }
        var code = app.querySelector(".bar .code");
        if (code) { code.remove(); }
      });
      document.title = def.titre[lg];
      if (def.brancher) { def.brancher(vis.querySelector("main"), lg); }
      signaler();
      var el = actif && vis.querySelector("#" + CSS.escape(actif));
      if (el) { el.focus(); }
      document.dispatchEvent(new CustomEvent("vigie:rendu"));
    }
    var dernier = blocVisible();
    var obs = new MutationObserver(function () { var v = blocVisible(); if (v !== dernier) { dernier = v; rendre(); } });
    document.querySelectorAll("[data-lang]").forEach(function (b) { obs.observe(b, { attributes: true, attributeFilter: ["hidden"] }); });
    setInterval(function () {
      var c = document.querySelector("[data-lang]:not([hidden]) .clock");
      if (c && c.lastChild && c.lastChild.nodeType === 3) { c.lastChild.nodeValue = horloge(new Date(), langue()); }
    }, 15000);
    rendre();
    return { rendre: rendre };
  }

  // Maintenance du récepteur déclaré. Le jeton de maintenance reste obligatoire.
  // L'aperçu précède toujours la confirmation, l'envoi et la possibilité de restauration.
  var TRX = {
    fr: {
      titre: "Configurer mon récepteur",
      intro: "Pour un récepteur neuf, ou qui n'émet pas ce qu'il faut. Rien n'est envoyé sans votre accord : aperçu d'abord, puis envoi commande par commande, chacune accusée par le récepteur.",
      modele: "Récepteur", port: "Port du récepteur relié ici", modeles: [["ublox_brut", "u-blox F9P / X20P — données brutes (conseillé)"],
        ["ublox_x20p", "u-blox F9P / X20P — RTCM 3 natif"], ["unicore_um980", "Unicore UM980 / UM982 — RTCM 3 natif"], ["septentrio_mosaic", "Septentrio mosaic-X5 / G5 — RTCM 3 natif"]],
      ports: [["usb", "USB"], ["uart1", "UART1 / COM1"], ["uart2", "UART2 / COM2"], ["usb2", "USB2 (mosaic)"]],
      graver: "Graver la configuration", graverX: "elle survivra à une coupure d'alimentation ; conseil : essayez d'abord sans graver",
      vitesse: "Passer le port du récepteur à 115 200 bauds", vitesseX: "envoyé en dernier, le port est ensuite rouvert à ce débit ; nécessaire aux données brutes",
      utilisateur: "Utilisateur du récepteur (firmware 4.15 et plus)", mdp: "Mot de passe", garder: "Le garder pour la station",
      garderX: "fichier secrets/septentrio-login, lisible par la station seule",
      apercu: "Voir ce qui sera envoyé", prep: "Préparation de l'aperçu…",
      reglages: function (n) { return "Réglages du récepteur (relus, rien n'est modifié) : " + n + " valeur(s) à changer."; },
      cle: "Clé", actuelle: "Actuelle", voulue: "Voulue", change: "À changer", ouiC: "oui",
      inconnues: function (k) { return "Clés inconnues de ce récepteur : " + k + ". L'envoi serait refusé : vérifiez le modèle choisi."; },
      lectureImp: "Lecture des réglages impossible", commandes: function (n) { return n + " commande(s), envoyées dans cet ordre :"; },
      deja: "Le récepteur porte déjà ces réglages : rien à envoyer.", sansLecture: "Sans lecture des réglages, l'envoi est refusé (vitesse du port, ou récepteur d'un autre modèle).",
      lu: "J'ai lu les commandes, je suis à côté du récepteur et je veux les envoyer", luX: "sans cette case, rien ne part",
      envoyer: "Envoyer au récepteur", envoi: "Envoi au récepteur, commande par commande, puis lecture de sa sortie (environ 15 s)…",
      dejaEnvoi: "Le récepteur porte déjà ces réglages : rien n'a été envoyé.", arret: "Envoi arrêté",
      nonEnvoyees: function (n) { return n + " commande(s) non envoyée(s)."; }, exigeUtil: "Le récepteur exige un utilisateur : donnez-le ci-dessus puis recommencez.",
      rienGrave: "Rien n'a été gravé : couper l'alimentation du récepteur rétablit sa configuration.", verifie: "Récepteur configuré et vérifié",
      brut: function (a, b, s) { return a + " mesures brutes RXM-RAWX et " + b + " trames de navigation lues en " + s + " s."; },
      rtcm: function (n, s, t) { return n + " trames RTCM 3 lues en " + s + " s (" + t + ")."; },
      grave: "Configuration gravée.", pasGrave: "Rien n'est gravé : une fois l'écoute concluante, recommencez en activant « Graver ».",
      incomplet: "Commandes accusées, sortie incomplète", absents: function (m) { return "messages absents " + m + "."; }, aucune: "aucune mesure lue.",
      leve: "En levé automatique, la position (1005) n'arrive qu'après quelques minutes.", loginGarde: "Utilisateur du récepteur gardé pour la station.",
      nouvelleVitesse: function (b) { return "Port du récepteur passé à " + b + " bauds."; }, refusee: "refusée : ", sansAccuse: "pas d'accusé",
      restaurer: "Revenir aux réglages d'avant", restaurerQ: "Revenir aux réglages d'avant ?", restaurerX: "Renvoyer au récepteur les valeurs relues avant l'envoi ?",
      restaurerOui: "Renvoyer", annuler: "Annuler", retourEnCours: "Retour aux réglages d'avant…", dejaAvant: "Le récepteur porte déjà les réglages d'avant.",
      retabli: "Réglages d'avant rétablis et relus conformes.", retourIncomplet: "Retour arrière incomplet : relisez les réglages (aperçu) ou coupez l'alimentation du récepteur si rien n'avait été gravé.",
      debitGarde: "Le débit du port du récepteur est laissé tel quel.", reecouter: "Écouter de nouveau le récepteur",
      enregistrerVitesse: "Enregistrer la nouvelle vitesse dans station.toml", etapes: "Commandes envoyées", envoyees: "Envoi"
    },
    en: {
      titre: "Configure my receiver",
      intro: "For a new receiver, or one that does not send what is needed. Nothing is sent without your agreement: preview first, then sending command by command, each acknowledged by the receiver.",
      modele: "Receiver", port: "Receiver port connected here", modeles: [["ublox_brut", "u-blox F9P / X20P — raw data (recommended)"],
        ["ublox_x20p", "u-blox F9P / X20P — native RTCM 3"], ["unicore_um980", "Unicore UM980 / UM982 — native RTCM 3"], ["septentrio_mosaic", "Septentrio mosaic-X5 / G5 — native RTCM 3"]],
      ports: [["usb", "USB"], ["uart1", "UART1 / COM1"], ["uart2", "UART2 / COM2"], ["usb2", "USB2 (mosaic)"]],
      graver: "Save the configuration permanently", graverX: "it will survive a power cut; advice: try first without saving",
      vitesse: "Switch the receiver port to 115,200 baud", vitesseX: "sent last, the port is then reopened at this rate; needed for raw data",
      utilisateur: "Receiver user (firmware 4.15 and later)", mdp: "Password", garder: "Keep it for the station",
      garderX: "file secrets/septentrio-login, readable by the station only",
      apercu: "See what will be sent", prep: "Preparing the preview…",
      reglages: function (n) { return "Receiver settings (read back, nothing changed): " + n + " value(s) to change."; },
      cle: "Key", actuelle: "Current", voulue: "Wanted", change: "To change", ouiC: "yes",
      inconnues: function (k) { return "Keys unknown to this receiver: " + k + ". Sending would be refused: check the chosen model."; },
      lectureImp: "Settings could not be read", commandes: function (n) { return n + " command(s), sent in this order:"; },
      deja: "The receiver already has these settings: nothing to send.", sansLecture: "Without reading the settings, sending is refused (port speed, or receiver of another model).",
      lu: "I have read the commands, I am next to the receiver and I want to send them", luX: "without this, nothing is sent",
      envoyer: "Send to the receiver", envoi: "Sending to the receiver, command by command, then reading its output (about 15 s)…",
      dejaEnvoi: "The receiver already has these settings: nothing was sent.", arret: "Sending stopped",
      nonEnvoyees: function (n) { return n + " command(s) not sent."; }, exigeUtil: "The receiver requires a user: enter it above and start again.",
      rienGrave: "Nothing was saved: cutting the receiver's power restores its configuration.", verifie: "Receiver configured and checked",
      brut: function (a, b, s) { return a + " raw RXM-RAWX measurements and " + b + " navigation frames read in " + s + " s."; },
      rtcm: function (n, s, t) { return n + " RTCM 3 frames read in " + s + " s (" + t + ")."; },
      grave: "Configuration saved permanently.", pasGrave: "Nothing is saved: once listening is conclusive, start again with \"Save\" on.",
      incomplet: "Commands acknowledged, incomplete output", absents: function (m) { return "missing messages " + m + "."; }, aucune: "no measurement read.",
      leve: "In automatic survey, the position (1005) only arrives after a few minutes.", loginGarde: "Receiver user kept for the station.",
      nouvelleVitesse: function (b) { return "Receiver port switched to " + b + " baud."; }, refusee: "refused: ", sansAccuse: "no acknowledgement",
      restaurer: "Go back to the previous settings", restaurerQ: "Go back to the previous settings?", restaurerX: "Send back to the receiver the values read before sending?",
      restaurerOui: "Send back", annuler: "Cancel", retourEnCours: "Going back to the previous settings…", dejaAvant: "The receiver already has the previous settings.",
      retabli: "Previous settings restored and read back as expected.", retourIncomplet: "Incomplete rollback: read the settings again (preview) or cut the receiver's power if nothing had been saved.",
      debitGarde: "The receiver port rate is left as it is.", reecouter: "Listen to the receiver again",
      enregistrerVitesse: "Save the new speed in station.toml", etapes: "Commands sent", envoyees: "Sending"
    }
  };
  function configRx(o) {
    var C = { modele: "ublox_brut", port: "usb", grave: false, vitesse: false, utilisateur: "", mdp: "", garder: false, ok: false,
      apercu: null, msg: null, apres: false, backup: null, persisted: false, newBaud: null, occupe: false };
    function vitesseVisible() { return (o.entree() || {}).kind === "serial"; }
    function reset() { C.apercu = null; C.ok = false; C.apres = false; C.msg = null; }
    function req(confirm) {
      var b = { input: o.entree(), model: C.modele, port: C.port, rate_hz: 1, persist: C.grave, confirm: confirm };
      if (vitesseVisible() && C.vitesse) { b.uart_baud = 115200; }
      if (C.modele === "septentrio_mosaic" && C.utilisateur.trim()) { b.login = { user: C.utilisateur.trim(), password: C.mdp, save: C.garder }; }
      return b;
    }
    function fmtv(v) { return v === null || v === undefined ? "—" : String(v); }
    function apercuHtml(lg, r) {
      var t = TRX[lg], h = (r.notes || []).map(function (n) { return texte(esc(n)); }).join("");
      h += (r.warnings || []).map(function (w) { return message("warn", "", esc(w)); }).join("");
      if (r.diff) {
        h += texte("<b>" + esc(t.reglages(r.diff.changed)) + "</b>");
        h += tableau([t.cle, t.actuelle, t.voulue, t.change], r.diff.lines.map(function (l) {
          return [esc(l.name), esc(fmtv(l.current)), esc(fmtv(l.wanted)), l.changes ? esc(t.ouiC) : ""];
        }), [true, true, true, false]);
        if (r.diff.unknown && r.diff.unknown.length) { h += message("warn", "", esc(t.inconnues(r.diff.unknown.join(", ")))); }
      }
      if (r.diff_error) { h += message("err", t.lectureImp, esc(r.diff_error)); }
      h += texte("<b>" + esc(t.commandes(r.commands.length)) + "</b>") + lignesCode(r.commands.map(function (c) { return { texte: c }; }));
      return pile(h);
    }
    function html(lg) {
      var t = TRX[lg], e = o.entree() || {}, sept = C.modele === "septentrio_mosaic";
      var h = texte(esc(t.intro));
      h += champs(champ({ id: "rx-modele", label: t.modele, options: t.modeles, valeur: C.modele }) +
        champ({ id: "rx-port", label: t.port, options: t.ports, valeur: C.port }), 2, { style: "margin-top:16px" });
      h += '<div style="display:flex;flex-direction:column;gap:8px">' + bascule({ id: "rx-grave", titre: t.graver, petit: t.graverX, actif: C.grave, icone: "telecharger" }) +
        (vitesseVisible() ? bascule({ id: "rx-vitesse", titre: t.vitesse, petit: t.vitesseX, actif: C.vitesse, icone: "liaisons" }) : "") + "</div>";
      if (sept) {
        h += champs(champ({ id: "rx-utilisateur", label: t.utilisateur, valeur: C.utilisateur, attrs: { autocomplete: "off" } }) +
          champ({ id: "rx-mdp", label: t.mdp, type: "password", valeur: C.mdp, attrs: { autocomplete: "new-password" } }), 2) +
          bascule({ id: "rx-garder", titre: t.garder, petit: t.garderX, actif: C.garder, icone: "cadenas" });
      }
      h += boutons(bouton(t.apercu, { id: "rx-apercu", icone: "oeil", desactive: C.occupe }));
      if (C.apercu) { h += '<div id="rx-sortie">' + apercuHtml(lg, C.apercu) + "</div>"; }
      var r = C.apercu, deja = r && r.diff && r.diff.changed === 0 && !r.diff.unknown.length && !r.persist;
      if (r && !deja && !r.diff_error && !C.apres) {
        h += '<div id="rx-confirmer" style="display:flex;flex-direction:column;gap:8px">' + bascule({ id: "rx-ok", titre: t.lu, petit: t.luX, actif: C.ok, icone: "warn" }) +
          boutons(bouton(t.envoyer, { id: "rx-envoyer", genre: "principal", desactive: !C.ok || C.occupe })) + "</div>";
      }
      h += '<div id="rx-msg" role="status">' + (C.msg ? message(C.msg[0], C.msg[1], esc(C.msg[2] || ""), C.msg[3] || "") : "") + "</div>";
      if (C.apres) {
        h += boutons((C.backup ? bouton(t.restaurer, { id: "rx-restaurer", icone: "relancer", desactive: C.occupe }) : "") +
          (C.newBaud ? bouton(t.enregistrerVitesse, { id: "rx-enr-vitesse", genre: "principal" }) : ""));
      }
      return pile(h);
    }
    function etapesHtml(lg, steps) {
      var t = TRX[lg];
      return lignesCode((steps || []).map(function (s) {
        var k = s.reply && s.reply.kind;
        return { etat: k === "ack" ? "✓" : "✗", texte: s.command.length > 90 ? s.command.slice(0, 90) + "…" : s.command,
          suite: k === "refused" ? t.refusee + (s.reply.detail || "") : k === "timeout" ? t.sansAccuse : "" };
      }));
    }
    function apercu() {
      var lg = langue(), t = TRX[lg];
      reset(); C.occupe = true; C.msg = ["info", t.prep, ""]; o.rendre();
      o.appel("/api/setup/receiver/preview", req(false)).then(function (r) {
        C.apercu = r; C.restore = r.restore;
        var deja = r.diff && r.diff.changed === 0 && !r.diff.unknown.length && !r.persist;
        C.msg = deja ? ["ok", t.deja, ""] : r.diff_error ? ["err", t.sansLecture, ""] : null;
      }, function (e) { C.msg = ["err", e.message, ""]; }).then(function () { C.occupe = false; o.rendre(); });
    }
    function envoyer() {
      if (!C.ok) { return; }
      var lg = langue(), t = TRX[lg];
      C.occupe = true; C.msg = ["info", t.envoi, ""]; o.rendre();
      o.appel("/api/setup/receiver/apply", req(true)).then(function (r) {
        C.ok = false; C.apres = true;
        if (r.already) { C.msg = ["ok", t.dejaEnvoi, ""]; }
        else {
          var v = r.verification, genre, titre, x;
          if (!r.completed) {
            genre = "err"; titre = t.arret;
            x = t.nonEnvoyees(r.not_sent) + (r.unauthorized ? " " + t.exigeUtil : "") + (r.persist ? "" : " " + t.rienGrave);
          } else if (v && v.ok) {
            genre = "ok"; titre = t.verifie;
            x = (v.ubx_rawx ? t.brut(v.ubx_rawx, v.ubx_sfrbx, Math.round(v.seconds)) : t.rtcm(v.frames, Math.round(v.seconds), Object.keys(v.types || {}).join(" "))) +
              " " + (r.persist ? t.grave : t.pasGrave);
          } else {
            genre = "warn"; titre = t.incomplet;
            x = (v && v.missing && v.missing.length ? t.absents(v.missing.join(" ")) : t.aucune);
          }
          if (r.new_baud) {
            x += " " + t.nouvelleVitesse(r.new_baud);
            C.newBaud = r.new_baud;
            if (o.vitesse) { o.vitesse(r.new_baud); }
          }
          C.msg = [genre, titre, x, etapesHtml(lg, r.steps)];
          C.backup = r.backup || null; C.persisted = !!r.persist;
        }
      }, function (e) { C.msg = ["err", e.message, ""]; }).then(function () { C.occupe = false; o.rendre(); });
    }
    function restaurer(main) {
      var lg = langue(), t = TRX[lg];
      if (!C.backup) { return; }
      confirmer(main.closest(".app"), { titre: t.restaurerQ, texte: t.restaurerX, oui: t.restaurerOui, non: t.annuler }).then(function (oui) {
        if (!oui) { return; }
        C.occupe = true; C.msg = ["info", t.retourEnCours, ""]; o.rendre();
        o.appel("/api/setup/receiver/restore", { input: o.entree(), backup: C.backup, persist: !!C.persisted, confirm: true }).then(function (r) {
          var garde = r.baud_kept ? " " + t.debitGarde : "";
          C.msg = r.already ? ["ok", t.dejaAvant, garde] : r.conform ? ["ok", t.retabli, garde] : ["err", t.retourIncomplet, garde];
        }, function (e) { C.msg = ["err", e.message, ""]; }).then(function () { C.occupe = false; o.rendre(); });
      });
    }
    function brancher(main) {
      var $ = function (i) { return main.querySelector("#" + i); };
      if (!$("rx-modele")) { return; }
      $("rx-modele").addEventListener("change", function (ev) { C.modele = ev.target.value; reset(); o.rendre(); });
      $("rx-port").addEventListener("change", function (ev) { C.port = ev.target.value; reset(); o.rendre(); });
      $("rx-grave").addEventListener("click", function () { C.grave = !C.grave; reset(); o.rendre(); });
      if ($("rx-vitesse")) { $("rx-vitesse").addEventListener("click", function () { C.vitesse = !C.vitesse; reset(); o.rendre(); }); }
      if ($("rx-utilisateur")) {
        $("rx-utilisateur").addEventListener("input", function (ev) { C.utilisateur = ev.target.value; });
        $("rx-mdp").addEventListener("input", function (ev) { C.mdp = ev.target.value; });
        $("rx-garder").addEventListener("click", function () { C.garder = !C.garder; o.rendre(); });
      }
      $("rx-apercu").addEventListener("click", apercu);
      if ($("rx-ok")) { $("rx-ok").addEventListener("click", function () { C.ok = !C.ok; o.rendre(); }); }
      if ($("rx-envoyer")) { $("rx-envoyer").addEventListener("click", envoyer); }
      if ($("rx-restaurer")) { $("rx-restaurer").addEventListener("click", function () { restaurer(main); }); }
      if ($("rx-enr-vitesse")) { $("rx-enr-vitesse").addEventListener("click", function () { o.enregistrerVitesse(C.newBaud); }); }
    }
    return { html: html, brancher: brancher, etat: C, titre: function (lg) { return TRX[lg].titre; },
      choisir: function (m, p) { if (m) { C.modele = m; } if (p) { C.port = p; } reset(); }, reset: reset };
  }

  return { esc: esc, langue: langue, icone: icone, texte: texte, note: note, pile: pile, bouton: bouton, boutons: boutons,
    entetePage: entetePage, panneau: panneau, grille: grille, champ: champ, champs: champs, bascule: bascule, choix: choix,
    pastille: pastille, message: message, kv: kv, tableau: tableau, lignesCode: lignesCode, etapes: etapes, barre: barre,
    dialogue: dialogue, confirmer: confirmer, piege: piege, brut: brut, api: api, Refus: Refus, connexion: connexion,
    autonome: autonome, horloge: horloge, configRx: configRx };
})();

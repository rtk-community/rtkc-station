// SPDX-License-Identifier: AGPL-3.0-or-later
// Fichier produit par c_port/station-reseau/tools/vigie_gabarits.py à partir des dessins de la
// Station : ne pas modifier à la main. Balisage exact des dessins ; les repères {{…}} sont remplis
// par coquille.js avec les données de la Station.
"use strict";
var VIGIE_GABARITS = {
 "icones": {
  "accueil.html": "<svg aria-hidden=\"true\" width=\"18\" height=\"18\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><path d=\"M3 11.5 12 4l9 7.5\"/><path d=\"M5.5 10v9.5h13V10\"/><path d=\"M10 19.5v-5h4v5\"/></svg>",
  "reglages.html": "<svg aria-hidden=\"true\" width=\"18\" height=\"18\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><path d=\"M4 7h9M17 7h3M4 17h3M11 17h9\"/><circle cx=\"15\" cy=\"7\" r=\"2\"/><circle cx=\"9\" cy=\"17\" r=\"2\"/></svg>",
  "enregistrements.html": "<svg aria-hidden=\"true\" width=\"18\" height=\"18\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><ellipse cx=\"12\" cy=\"6\" rx=\"7.5\" ry=\"3\"/><path d=\"M4.5 6v12c0 1.7 3.4 3 7.5 3s7.5-1.3 7.5-3V6\"/><path d=\"M4.5 12c0 1.7 3.4 3 7.5 3s7.5-1.3 7.5-3\"/></svg>",
  "flux.html": "<svg aria-hidden=\"true\" width=\"18\" height=\"18\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><path d=\"M3 12h4l2.5-7 5 14 2.5-7h4\"/></svg>",
  "diagnostics.html": "<svg aria-hidden=\"true\" width=\"18\" height=\"18\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><circle cx=\"11\" cy=\"11\" r=\"6.500\"/><path d=\"m20 20-4.200-4.200\"/></svg>",
  "systeme.html": "<svg aria-hidden=\"true\" width=\"18\" height=\"18\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><rect x=\"6\" y=\"6\" width=\"12\" height=\"12\" rx=\"2\"/><path d=\"M9.5 2.5v3.5M14.5 2.5v3.5M9.5 18v3.5M14.5 18v3.5M2.5 9.5H6M2.5 14.5H6M18 9.5h3.5M18 14.5h3.5\"/></svg>"
 },
 "fr": {
  "entete": "<header class=\"top\"><div class=\"wrap\"><div class=\"bar\">\n<svg role=\"img\" aria-label=\"RTKC\" width=\"38\" height=\"38\" viewBox=\"0 0 36 36\" style=\"flex:none\"><rect width=\"36\" height=\"36\" rx=\"10\" style=\"fill:var(--ink)\"/><circle cx=\"18\" cy=\"21\" r=\"3\" style=\"fill:var(--bg)\"/><path d=\"M11 21a7 7 0 0 1 14 0M6.500 21a11.500 11.500 0 0 1 23 0\" fill=\"none\" stroke-width=\"2.400\" stroke-linecap=\"round\" style=\"stroke:var(--bg)\"/></svg>\n<div style=\"flex:1 1 0;min-width:0\"><div style=\"font-size:11px;font-weight:600;letter-spacing:.14em;text-transform:uppercase;color:var(--mut)\">RTKC Station</div>\n<div style=\"display:flex;align-items:center;gap:4px 10px;flex-wrap:wrap\"><span class=\"nm\" style=\"font-family:'Bricolage Grotesque','IBM Plex Sans',sans-serif;font-weight:600;letter-spacing:-.01em;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;max-width:100%\">{{NOM}}</span>\n<span class=\"code\" style=\"font-family:'IBM Plex Mono',ui-monospace,monospace;font-size:12px;padding:2px 8px;border-radius:6px;border:1px solid var(--line);color:var(--ink2)\">{{CODE}}</span></div></div>\n<div class=\"clock\" style=\"align-items:center;gap:8px;font-family:'IBM Plex Mono',ui-monospace,monospace;font-size:13px;color:var(--ink2)\"><svg aria-hidden=\"true\" width=\"16\" height=\"16\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"var(--mut)\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><circle cx=\"12\" cy=\"12\" r=\"9\"/><path d=\"M12 7v5l3.500 2\"/></svg>{{HEURE}}</div>\n<div style=\"display:flex;gap:8px;flex:none\">\n<button type=\"button\" class=\"dispb\" aria-expanded=\"false\" aria-controls=\"affichage\" data-act=\"menu\"><svg aria-hidden=\"true\" width=\"20\" height=\"20\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><rect x=\"3\" y=\"4\" width=\"18\" height=\"12\" rx=\"2\"/><path d=\"M8 20h8M12 16v4\"/><path d=\"M9.500 10h5\"/></svg><span class=\"lg\">Affichage</span></button>\n<button type=\"button\" aria-label=\"{{ALERTES_ARIA}}\" style=\"position:relative;width:44px;height:44px;border-radius:12px;background:var(--p2);border:1px solid var(--line);color:var(--ink);display:flex;align-items:center;justify-content:center;cursor:pointer\"><svg aria-hidden=\"true\" width=\"20\" height=\"20\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><path d=\"M6 16.5V11a6 6 0 0 1 12 0v5.5l1.5 2h-15z\"/><path d=\"M10 21h4\"/></svg>{{PASTILLE}}</button>\n<button type=\"button\" aria-label=\"Compte\" style=\"width:44px;height:44px;border-radius:12px;background:var(--p2);border:1px solid var(--line);color:var(--ink);display:flex;align-items:center;justify-content:center;cursor:pointer\"><svg aria-hidden=\"true\" width=\"20\" height=\"20\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><circle cx=\"12\" cy=\"8.500\" r=\"3.500\"/><path d=\"M5 20c.8-3.500 3.500-5.500 7-5.500s6.200 2 7 5.500\"/></svg></button>\n</div></div>\n",
  "pastille": "<span style=\"position:absolute;top:-4px;right:-4px;min-width:20px;height:20px;padding:0 5px;border-radius:10px;background:var(--{{FOND}});color:var(--onacc);font:600 12px 'IBM Plex Mono',ui-monospace,monospace;display:flex;align-items:center;justify-content:center\">{{N}}</span>",
  "pastille_onglet": "<span style=\"min-width:20px;height:20px;padding:0 6px;border-radius:10px;background:var(--{{FOND}});color:var(--onacc);font:600 11.5px 'IBM Plex Mono',ui-monospace,monospace;display:inline-flex;align-items:center;justify-content:center\">{{N}}</span>",
  "menu": "<div data-menu hidden>\n<div id=\"affichage\" class=\"menu\" role=\"dialog\" aria-label=\"Affichage\">\n<div style=\"display:flex;align-items:center;justify-content:space-between;gap:12px\"><span style=\"font-family:'Bricolage Grotesque','IBM Plex Sans',sans-serif;font-size:17px;font-weight:600\">Affichage</span>\n<button type=\"button\" class=\"x\" aria-label=\"Fermer\" data-act=\"menu\"><svg aria-hidden=\"true\" width=\"18\" height=\"18\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><path d=\"M6 6l12 12M18 6 6 18\"/></svg></button></div>\n<div class=\"mrow\"><span class=\"ml\">Langue</span><div class=\"seg\" role=\"group\" aria-label=\"Langue\">\n<button type=\"button\" aria-pressed=\"false\" data-p=\"fr\" data-act=\"fr\">Français</button><button type=\"button\" aria-pressed=\"false\" data-p=\"en\" data-act=\"en\">English</button></div></div>\n<div class=\"mrow\"><span class=\"ml\">Thème</span><div class=\"seg\" role=\"group\" aria-label=\"Thème\">\n<button type=\"button\" aria-pressed=\"false\" data-p=\"dark\" data-act=\"dark\"><svg aria-hidden=\"true\" width=\"16\" height=\"16\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><path d=\"M20 14.500A8 8 0 1 1 9.500 4a6.500 6.500 0 0 0 10.500 10.500z\"/></svg>Sombre</button><button type=\"button\" aria-pressed=\"false\" data-p=\"light\" data-act=\"light\"><svg aria-hidden=\"true\" width=\"16\" height=\"16\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><circle cx=\"12\" cy=\"12\" r=\"4\"/><path d=\"M12 2.500v2M12 19.500v2M2.500 12h2M19.500 12h2M5.300 5.300l1.400 1.400M17.300 17.300l1.400 1.400M5.300 18.700l1.400-1.400M17.300 6.700l1.400-1.400\"/></svg>Clair</button></div></div>\n<button type=\"button\" class=\"tg\" aria-pressed=\"false\" data-p=\"cb\" data-act=\"cb\"><svg aria-hidden=\"true\" width=\"18\" height=\"18\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><path d=\"M2.5 12S6 5.5 12 5.5 21.5 12 21.5 12 18 18.5 12 18.5 2.5 12 2.5 12z\"/><circle cx=\"12\" cy=\"12\" r=\"3\"/></svg><span style=\"flex:1;text-align:left\">Couleurs pour daltoniens<small>bleu, jaune et vermillon, avec des motifs</small></span><span class=\"k\" aria-hidden=\"true\"></span></button>\n<button type=\"button\" class=\"tg\" aria-pressed=\"false\" data-p=\"still\" data-act=\"still\"><svg aria-hidden=\"true\" width=\"18\" height=\"18\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><circle cx=\"12\" cy=\"12\" r=\"9\"/><path d=\"M10 9v6M14 9v6\"/></svg><span style=\"flex:1;text-align:left\">Arrêter les animations<small>aussi arrêtées si l'appareil le demande</small></span><span class=\"k\" aria-hidden=\"true\"></span></button>\n<p style=\"margin:0;font-size:12px;color:var(--mut)\">Ces choix sont gardés sur cet appareil.</p>\n</div></div></div></header>",
  "onglets_aria": "Rubriques",
  "onglets": [
   [
    "accueil.html",
    "État"
   ],
   [
    "reglages.html",
    "Réglages"
   ],
   [
    "enregistrements.html",
    "Enregistrements"
   ],
   [
    "flux.html",
    "Flux"
   ],
   [
    "diagnostics.html",
    "Diagnostics"
   ],
   [
    "systeme.html",
    "Système"
   ]
  ],
  "sous": {
   "accueil.html": {
    "aria": "Sous-rubriques : État",
    "liens": [
     [
      "accueil.html",
      "Vue d'ensemble"
     ],
     [
      "etat-ciel.html",
      "Ciel et signal"
     ],
     [
      "etat-position.html",
      "Position"
     ],
     [
      "etat-liaisons.html",
      "Liaisons"
     ],
     [
      "etat-journal.html",
      "Journal"
     ]
    ]
   },
   "reglages.html": {
    "aria": "Sous-rubriques : Réglages",
    "liens": [
     [
      "reglages.html",
      "Récepteur 1 · Toit nord"
     ],
     [
      "reglages-r2.html",
      "Récepteur 2 · Mât sud"
     ],
     [
      "reglages-r3.html",
      "Récepteur 3 · Banc d'essai"
     ],
     [
      "reglages-station.html",
      "Station"
     ],
     [
      "reglages-avance.html",
      "Avancé"
     ],
     [
      "reglages-appairage.html",
      "Appairage"
     ],
     [
      "reglages-donnees.html",
      "Données"
     ]
    ]
   },
   "enregistrements.html": {
    "aria": "Sous-rubriques : Enregistrements",
    "liens": [
     [
      "enregistrements.html",
      "Tous les récepteurs"
     ],
     [
      "enregistrements-r1.html",
      "Récepteur 1"
     ],
     [
      "enregistrements-r2.html",
      "Récepteur 2"
     ],
     [
      "enregistrements-r3.html",
      "Récepteur 3"
     ]
    ]
   },
   "flux.html": {
    "aria": "Sous-rubriques : Flux",
    "liens": [
     [
      "flux.html",
      "Comparaison"
     ],
     [
      "flux-qualite.html",
      "Qualité du signal"
     ],
     [
      "flux-dispo.html",
      "Disponibilité"
     ],
     [
      "flux-detail.html",
      "Détail par récepteur"
     ]
    ]
   },
   "diagnostics.html": {
    "aria": "Sous-rubriques : Diagnostics",
    "liens": [
     [
      "diagnostics.html",
      "Bilan"
     ],
     [
      "diagnostics-recepteurs.html",
      "Récepteurs"
     ],
     [
      "diagnostics-reseau.html",
      "Réseau"
     ],
     [
      "diagnostics-machine.html",
      "Micro-ordinateur"
     ],
     [
      "diagnostics-journaux.html",
      "Journaux"
     ]
    ]
   },
   "systeme.html": {
    "aria": "Sous-rubriques : Système",
    "liens": [
     [
      "systeme.html",
      "Machine"
     ],
     [
      "systeme-programme.html",
      "Programme"
     ],
     [
      "systeme-recepteurs.html",
      "Récepteurs"
     ],
     [
      "systeme-maj.html",
      "Mises à jour"
     ],
     [
      "systeme-sauvegardes.html",
      "Sauvegardes"
     ],
     [
      "systeme-disques.html",
      "Disques et données"
     ],
     [
      "systeme-arret.html",
      "Arrêt et redémarrage"
     ]
    ]
   }
  },
  "sous_debut": "<div class=\"wrap subrow\"><nav class=\"subs\" aria-label=\"",
  "sous_style": " style=\"flex:1 1 auto;min-width:0\"",
  "perime": "<div class=\"stale\" role=\"group\" aria-label=\"{{ARIA}}\">",
  "stalebar": "<p class=\"stalebar\"><svg aria-hidden=\"true\" width=\"16\" height=\"16\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"var(--ink2)\" stroke-width=\"2\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><circle cx=\"12\" cy=\"12\" r=\"9\"/><path d=\"M12 7v5l3.500 2\"/></svg><span>{{TEXTE}}</span></p>"
 },
 "en": {
  "entete": "<header class=\"top\"><div class=\"wrap\"><div class=\"bar\">\n<svg role=\"img\" aria-label=\"RTKC\" width=\"38\" height=\"38\" viewBox=\"0 0 36 36\" style=\"flex:none\"><rect width=\"36\" height=\"36\" rx=\"10\" style=\"fill:var(--ink)\"/><circle cx=\"18\" cy=\"21\" r=\"3\" style=\"fill:var(--bg)\"/><path d=\"M11 21a7 7 0 0 1 14 0M6.500 21a11.500 11.500 0 0 1 23 0\" fill=\"none\" stroke-width=\"2.400\" stroke-linecap=\"round\" style=\"stroke:var(--bg)\"/></svg>\n<div style=\"flex:1 1 0;min-width:0\"><div style=\"font-size:11px;font-weight:600;letter-spacing:.14em;text-transform:uppercase;color:var(--mut)\">RTKC Station</div>\n<div style=\"display:flex;align-items:center;gap:4px 10px;flex-wrap:wrap\"><span class=\"nm\" style=\"font-family:'Bricolage Grotesque','IBM Plex Sans',sans-serif;font-weight:600;letter-spacing:-.01em;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;max-width:100%\">{{NOM}}</span>\n<span class=\"code\" style=\"font-family:'IBM Plex Mono',ui-monospace,monospace;font-size:12px;padding:2px 8px;border-radius:6px;border:1px solid var(--line);color:var(--ink2)\">{{CODE}}</span></div></div>\n<div class=\"clock\" style=\"align-items:center;gap:8px;font-family:'IBM Plex Mono',ui-monospace,monospace;font-size:13px;color:var(--ink2)\"><svg aria-hidden=\"true\" width=\"16\" height=\"16\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"var(--mut)\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><circle cx=\"12\" cy=\"12\" r=\"9\"/><path d=\"M12 7v5l3.500 2\"/></svg>{{HEURE}}</div>\n<div style=\"display:flex;gap:8px;flex:none\">\n<button type=\"button\" class=\"dispb\" aria-expanded=\"false\" aria-controls=\"affichage\" data-act=\"menu\"><svg aria-hidden=\"true\" width=\"20\" height=\"20\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><rect x=\"3\" y=\"4\" width=\"18\" height=\"12\" rx=\"2\"/><path d=\"M8 20h8M12 16v4\"/><path d=\"M9.500 10h5\"/></svg><span class=\"lg\">Display</span></button>\n<button type=\"button\" aria-label=\"{{ALERTES_ARIA}}\" style=\"position:relative;width:44px;height:44px;border-radius:12px;background:var(--p2);border:1px solid var(--line);color:var(--ink);display:flex;align-items:center;justify-content:center;cursor:pointer\"><svg aria-hidden=\"true\" width=\"20\" height=\"20\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><path d=\"M6 16.5V11a6 6 0 0 1 12 0v5.5l1.5 2h-15z\"/><path d=\"M10 21h4\"/></svg>{{PASTILLE}}</button>\n<button type=\"button\" aria-label=\"Account\" style=\"width:44px;height:44px;border-radius:12px;background:var(--p2);border:1px solid var(--line);color:var(--ink);display:flex;align-items:center;justify-content:center;cursor:pointer\"><svg aria-hidden=\"true\" width=\"20\" height=\"20\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><circle cx=\"12\" cy=\"8.500\" r=\"3.500\"/><path d=\"M5 20c.8-3.500 3.500-5.500 7-5.500s6.200 2 7 5.500\"/></svg></button>\n</div></div>\n",
  "pastille": "<span style=\"position:absolute;top:-4px;right:-4px;min-width:20px;height:20px;padding:0 5px;border-radius:10px;background:var(--{{FOND}});color:var(--onacc);font:600 12px 'IBM Plex Mono',ui-monospace,monospace;display:flex;align-items:center;justify-content:center\">{{N}}</span>",
  "pastille_onglet": "<span style=\"min-width:20px;height:20px;padding:0 6px;border-radius:10px;background:var(--{{FOND}});color:var(--onacc);font:600 11.5px 'IBM Plex Mono',ui-monospace,monospace;display:inline-flex;align-items:center;justify-content:center\">{{N}}</span>",
  "menu": "<div data-menu hidden>\n<div id=\"affichage\" class=\"menu\" role=\"dialog\" aria-label=\"Display\">\n<div style=\"display:flex;align-items:center;justify-content:space-between;gap:12px\"><span style=\"font-family:'Bricolage Grotesque','IBM Plex Sans',sans-serif;font-size:17px;font-weight:600\">Display</span>\n<button type=\"button\" class=\"x\" aria-label=\"Close\" data-act=\"menu\"><svg aria-hidden=\"true\" width=\"18\" height=\"18\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><path d=\"M6 6l12 12M18 6 6 18\"/></svg></button></div>\n<div class=\"mrow\"><span class=\"ml\">Language</span><div class=\"seg\" role=\"group\" aria-label=\"Language\">\n<button type=\"button\" aria-pressed=\"false\" data-p=\"fr\" data-act=\"fr\">Français</button><button type=\"button\" aria-pressed=\"false\" data-p=\"en\" data-act=\"en\">English</button></div></div>\n<div class=\"mrow\"><span class=\"ml\">Theme</span><div class=\"seg\" role=\"group\" aria-label=\"Theme\">\n<button type=\"button\" aria-pressed=\"false\" data-p=\"dark\" data-act=\"dark\"><svg aria-hidden=\"true\" width=\"16\" height=\"16\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><path d=\"M20 14.500A8 8 0 1 1 9.500 4a6.500 6.500 0 0 0 10.500 10.500z\"/></svg>Dark</button><button type=\"button\" aria-pressed=\"false\" data-p=\"light\" data-act=\"light\"><svg aria-hidden=\"true\" width=\"16\" height=\"16\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><circle cx=\"12\" cy=\"12\" r=\"4\"/><path d=\"M12 2.500v2M12 19.500v2M2.500 12h2M19.500 12h2M5.300 5.300l1.400 1.400M17.300 17.300l1.400 1.400M5.300 18.700l1.400-1.400M17.300 6.700l1.400-1.400\"/></svg>Light</button></div></div>\n<button type=\"button\" class=\"tg\" aria-pressed=\"false\" data-p=\"cb\" data-act=\"cb\"><svg aria-hidden=\"true\" width=\"18\" height=\"18\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><path d=\"M2.5 12S6 5.5 12 5.5 21.5 12 21.5 12 18 18.5 12 18.5 2.5 12 2.5 12z\"/><circle cx=\"12\" cy=\"12\" r=\"3\"/></svg><span style=\"flex:1;text-align:left\">Colour-blind palette<small>blue, yellow and vermilion, with patterns</small></span><span class=\"k\" aria-hidden=\"true\"></span></button>\n<button type=\"button\" class=\"tg\" aria-pressed=\"false\" data-p=\"still\" data-act=\"still\"><svg aria-hidden=\"true\" width=\"18\" height=\"18\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><circle cx=\"12\" cy=\"12\" r=\"9\"/><path d=\"M10 9v6M14 9v6\"/></svg><span style=\"flex:1;text-align:left\">Stop animations<small>also stopped when the device asks for it</small></span><span class=\"k\" aria-hidden=\"true\"></span></button>\n<p style=\"margin:0;font-size:12px;color:var(--mut)\">These choices are kept on this device.</p>\n</div></div></div></header>",
  "onglets_aria": "Sections",
  "onglets": [
   [
    "accueil.html",
    "Status"
   ],
   [
    "reglages.html",
    "Settings"
   ],
   [
    "enregistrements.html",
    "Recordings"
   ],
   [
    "flux.html",
    "Streams"
   ],
   [
    "diagnostics.html",
    "Diagnostics"
   ],
   [
    "systeme.html",
    "System"
   ]
  ],
  "sous": {
   "accueil.html": {
    "aria": "Subsections: Status",
    "liens": [
     [
      "accueil.html",
      "Overview"
     ],
     [
      "etat-ciel.html",
      "Sky and signal"
     ],
     [
      "etat-position.html",
      "Position"
     ],
     [
      "etat-liaisons.html",
      "Links"
     ],
     [
      "etat-journal.html",
      "Log"
     ]
    ]
   },
   "reglages.html": {
    "aria": "Subsections: Settings",
    "liens": [
     [
      "reglages.html",
      "Receiver 1 · North roof"
     ],
     [
      "reglages-r2.html",
      "Receiver 2 · South mast"
     ],
     [
      "reglages-r3.html",
      "Receiver 3 · Test bench"
     ],
     [
      "reglages-station.html",
      "Station"
     ],
     [
      "reglages-avance.html",
      "Advanced"
     ],
     [
      "reglages-appairage.html",
      "Pairing"
     ],
     [
      "reglages-donnees.html",
      "Données"
     ]
    ]
   },
   "enregistrements.html": {
    "aria": "Subsections: Recordings",
    "liens": [
     [
      "enregistrements.html",
      "All receivers"
     ],
     [
      "enregistrements-r1.html",
      "Receiver 1"
     ],
     [
      "enregistrements-r2.html",
      "Receiver 2"
     ],
     [
      "enregistrements-r3.html",
      "Receiver 3"
     ]
    ]
   },
   "flux.html": {
    "aria": "Subsections: Streams",
    "liens": [
     [
      "flux.html",
      "Comparison"
     ],
     [
      "flux-qualite.html",
      "Signal quality"
     ],
     [
      "flux-dispo.html",
      "Availability"
     ],
     [
      "flux-detail.html",
      "Per receiver"
     ]
    ]
   },
   "diagnostics.html": {
    "aria": "Subsections: Diagnostics",
    "liens": [
     [
      "diagnostics.html",
      "Summary"
     ],
     [
      "diagnostics-recepteurs.html",
      "Receivers"
     ],
     [
      "diagnostics-reseau.html",
      "Network"
     ],
     [
      "diagnostics-machine.html",
      "Computer"
     ],
     [
      "diagnostics-journaux.html",
      "Logs"
     ]
    ]
   },
   "systeme.html": {
    "aria": "Subsections: System",
    "liens": [
     [
      "systeme.html",
      "Machine"
     ],
     [
      "systeme-programme.html",
      "Program"
     ],
     [
      "systeme-recepteurs.html",
      "Receivers"
     ],
     [
      "systeme-maj.html",
      "Updates"
     ],
     [
      "systeme-sauvegardes.html",
      "Backups"
     ],
     [
      "systeme-disques.html",
      "Disks and data"
     ],
     [
      "systeme-arret.html",
      "Shutdown and restart"
     ]
    ]
   }
  },
  "sous_debut": "<div class=\"wrap subrow\"><nav class=\"subs\" aria-label=\"",
  "sous_style": " style=\"flex:1 1 auto;min-width:0\"",
  "perime": "<div class=\"stale\" role=\"group\" aria-label=\"{{ARIA}}\">",
  "stalebar": "<p class=\"stalebar\"><svg aria-hidden=\"true\" width=\"16\" height=\"16\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"var(--ink2)\" stroke-width=\"2\" stroke-linecap=\"round\" stroke-linejoin=\"round\" style=\"flex:none\"><circle cx=\"12\" cy=\"12\" r=\"9\"/><path d=\"M12 7v5l3.500 2\"/></svg><span>{{TEXTE}}</span></p>"
 }
};

#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
"""Gabarits communs des pages Vigie de la Station C, tirés des maquettes : vigie/gabarits.js.

Usage : python3 -I tools/vigie_gabarits.py DOSSIER_DES_MAQUETTES_DE_LA_STATION > vigie/gabarits.js

Le dossier est docs/maquettes/station-accueil/vigie de la branche travail/maquettes-complements.
On en tire le balisage exact, en français et en anglais, de ce qui est commun à toutes les pages de
la Station : l'en-tête (barre, nom, code, horloge, boutons), la pastille des alertes, le panneau
« Affichage », les onglets et leurs icônes, les sous-onglets de chaque onglet et la zone des
« dernières valeurs reçues » de l'état injoignable. Les valeurs fictives de la maquette (nom de la
Station, code, heure, alertes) sont remplacées par des repères {{…}} que coquille.js remplit avec
les données de la Station. Le script échoue si la maquette n'a pas la forme attendue : rien n'est
deviné. Fonction propre à la Station : même méthode que tools/vigie_gabarits.py du hub C.
"""
import json
import re
import sys
from pathlib import Path


def bloc(texte, langue):
    i = texte.find(f'<div data-lang="{langue}"')
    if i < 0:
        sys.exit(f'bloc {langue} introuvable')
    j = texte.find('<div data-lang="en"', i + 1) if langue == 'fr' else len(texte)
    return texte[i:j]


def un(motif, texte, quoi, drapeaux=re.S):
    m = re.findall(motif, texte, drapeaux)
    if len(m) != 1:
        sys.exit(f'{quoi} : {len(m)} correspondance(s) au lieu d\'une')
    return m[0]


def remplacer(texte, ancien, nouveau, quoi):
    if texte.count(ancien) != 1:
        sys.exit(f'{quoi} : « {ancien} » trouvé {texte.count(ancien)} fois')
    return texte.replace(ancien, nouveau)


# Pages qui portent les sous-onglets de chaque onglet (la première page de l'onglet).
ONGLETS = ('accueil.html', 'reglages.html', 'enregistrements.html', 'flux.html', 'diagnostics.html', 'systeme.html')


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    d = Path(sys.argv[1])
    lire = lambda n: (d / n).read_text(encoding='utf-8')
    sortie = {'fr': {}, 'en': {}}
    icones = {}
    acc = lire('accueil.html')
    fictif = {
        'fr': {'heure': 'dim. 6 déc. 2026 · 10:29', 'alertes': 'Alertes : 0 en cours', 'recu': '10:29:14',
               'perime': 'Dernières valeurs reçues à 10:29:14, peut-être dépassées',
               'stale': 'Dernières valeurs reçues à 10:29:14. Elles sont peut-être dépassées.'},
        'en': {'heure': 'Sun 6 Dec 2026 · 10:29', 'alertes': 'Alerts: 0 active', 'recu': '10:29:14',
               'perime': 'Last values received at 10:29:14, possibly out of date',
               'stale': 'Last values received at 10:29:14. They may be out of date.'},
    }
    for lg in ('fr', 'en'):
        b = bloc(acc, lg)
        f = fictif[lg]
        entete = un(r'(<header class="top">.*?)<nav class="tabs"', b, 'en-tête')
        entete = remplacer(entete, '>Ferme des Quatre-Vents</span>', '>{{NOM}}</span>', 'nom de la Station')
        entete = remplacer(entete, '>QVNT</span>', '>{{CODE}}</span>', 'code de la Station')
        entete = remplacer(entete, f['heure'] + '</div>', '{{HEURE}}</div>', 'horloge')
        entete = remplacer(entete, 'aria-label="' + f['alertes'] + '"', 'aria-label="{{ALERTES_ARIA}}"', 'alertes')
        # Cloche des alertes : la pastille vient après son icône, avant la fin du bouton.
        cloche = un(r'(aria-label="\{\{ALERTES_ARIA\}\}".*?</svg>)</button>', entete, 'bouton des alertes')
        entete = remplacer(entete, cloche + '</button>', cloche + '{{PASTILLE}}</button>', 'place de la pastille')
        sortie[lg]['entete'] = entete
        ba = bloc(lire('accueil-alerte.html'), lg)
        pastille = un(r'(<span style="position:absolute;top:-4px[^"]*">2</span>)', ba, 'pastille des alertes')
        pastille = remplacer(pastille, 'background:var(--warn)', 'background:var(--{{FOND}})', 'fond de la pastille')
        sortie[lg]['pastille'] = pastille.replace('>2</span>', '>{{N}}</span>')
        # Pastille de l'onglet « Diagnostics » (toutes les pages des
        # maquettes hors Accueil : même nombre que la cloche), après le libellé de l'onglet.
        bd = bloc(lire('diagnostics.html'), lg)
        onglet = un(r'<a href="diagnostics\.html"[^>]*><svg.*?</svg><span>[^<]+</span>(<span style="min-width:20px[^"]*">2</span>)</a>',
                    bd, 'pastille de l\'onglet Diagnostics')
        onglet = remplacer(onglet, 'background:var(--warn)', 'background:var(--{{FOND}})', 'fond de la pastille de l\'onglet')
        sortie[lg]['pastille_onglet'] = onglet.replace('>2</span>', '>{{N}}</span>')
        sortie[lg]['menu'] = un(r'(<div data-menu hidden>.*?</header>)', b, 'panneau Affichage')
        nav = un(r'(<nav class="tabs" aria-label="[^"]*">.*?</nav>)', b, 'onglets')
        sortie[lg]['onglets_aria'] = un(r'<nav class="tabs" aria-label="([^"]*)">', nav, 'nom des onglets')
        onglets = re.findall(r'<a href="([^"]+)" class="(?:on)?"(?: aria-current="page")?>(<svg.*?</svg>)<span>([^<]+)</span></a>', nav, re.S)
        if [h for h, _, _ in onglets] != list(ONGLETS):
            sys.exit(f'onglets : {[h for h, _, _ in onglets]}')
        sortie[lg]['onglets'] = [[h, l] for h, _, l in onglets]
        for h, s, _ in onglets:
            icones.setdefault(h, s)
            if icones[h] != s:
                sys.exit(f'icône de {h} différente selon la langue')
        sous = {}
        for page in ONGLETS:
            bp = bloc(lire(page), lg)
            aria = un(r'<nav class="subs" aria-label="([^"]*)"', bp, page + ' : sous-onglets')
            liens = re.findall(r'<a href="([^"]+)" class="(?:on)?"(?: aria-current="page")?>([^<]+)</a>', un(r'<nav class="subs"[^>]*>(.*?)</nav>', bp, page), re.S)
            sous[page] = {'aria': aria, 'liens': [[h, l] for h, l in liens]}
        sortie[lg]['sous'] = sous
        sortie[lg]['sous_debut'] = un(r'(<div class="wrap subrow"><nav class="subs" aria-label=")', b, 'début des sous-onglets')
        sortie[lg]['sous_style'] = un(r'<nav class="subs" aria-label="[^"]*"( style="[^"]*")>', b, 'style des sous-onglets')
        # Zone « dernières valeurs reçues » de l'état injoignable (accueil-injoignable.html).
        inj = bloc(lire('accueil-injoignable.html'), lg)
        perime = un(r'(<div class="stale" role="group" aria-label="[^"]*">)', inj, 'zone périmée')
        sortie[lg]['perime'] = remplacer(perime, f['perime'], '{{ARIA}}', 'nom de la zone périmée')
        barre = un(r'(<p class="stalebar">.*?</p>)', inj, 'barre de la zone périmée')
        sortie[lg]['stalebar'] = remplacer(barre, f['stale'], '{{TEXTE}}', 'texte de la zone périmée')
    print('// SPDX-License-Identifier: AGPL-3.0-or-later')
    print('// Fichier produit par c_port/station-reseau/tools/vigie_gabarits.py à partir des dessins de la')
    print('// Station : ne pas modifier à la main. Balisage exact des dessins ; les repères {{…}} sont remplis')
    print('// par coquille.js avec les données de la Station.')
    print('"use strict";')
    print('var VIGIE_GABARITS = ' + json.dumps({'icones': icones, 'fr': sortie['fr'], 'en': sortie['en']},
                                              ensure_ascii=False, indent=1) + ';')


if __name__ == '__main__':
    main()

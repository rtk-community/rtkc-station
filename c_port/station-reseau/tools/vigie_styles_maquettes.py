#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
"""Catalogue des attributs style des maquettes Vigie de la Station, pour le contrôle de style des pages
SANS MAQUETTE (scripts/test-station-vigie-sans-maquette.cjs) : une page sans maquette n'a le droit
qu'aux attributs style recopiés tels quels d'un composant de maquette.

Lit chaque fichier .html du dossier des maquettes (docs/maquettes/station-accueil/vigie/ de la branche
travail/maquettes-complements, français et anglais dans le même fichier), garde chaque valeur d'attribut
style qui n'écrit aucune couleur en dur (ni #…, ni rgb(), rgba(), hsl(), hsla() : couleurs en var(--…),
currentColor ou transparent seulement), et écrit la liste triée, sans doublon, en JSON.

Usage : vigie_styles_maquettes.py DOSSIER_DES_MAQUETTES > station-reseau/tests/styles-maquettes-vigie.json
"""
import html
import json
import re
import sys
from pathlib import Path

COULEUR = re.compile(r'#[0-9a-fA-F]{3,8}\b|\b(?:rgba?|hsla?)\(')


def main():
    d = Path(sys.argv[1])
    vus = set()
    fichiers = sorted(p for p in d.glob('*.html'))
    if not fichiers:
        raise SystemExit(f'aucune maquette dans {d}')
    for f in fichiers:
        for m in re.finditer(r'\sstyle="([^"]*)"', f.read_text(encoding='utf-8')):
            v = html.unescape(m.group(1))
            if not COULEUR.search(v):
                vus.add(v)
    json.dump({'source': 'docs/maquettes/station-accueil/vigie/*.html (branche travail/maquettes-complements)',
               'maquettes': [f.name for f in fichiers], 'styles': sorted(vus)}, sys.stdout, ensure_ascii=False, indent=0)
    sys.stdout.write('\n')


if __name__ == '__main__':
    main()

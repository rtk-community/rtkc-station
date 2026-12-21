#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
"""Banc du rendu partiel de la Vigie de la Station C (protocole c_port/docs/station-vigie-rendu-partiel.md) :
une Station C neuve sur 127.0.0.1 avec deux faux récepteurs (la même que tools/essai_vigie_station.py),
puis les pages relues à intervalle, mesurées dans Chromium (scripts/banc-station-vigie-rendu-partiel.cjs).
Écrit un fichier JSON et un tableau en Markdown. C'est une mesure : il n'échoue pas sur un seuil,
seulement si la Station ne démarre pas ou si le script de mesure s'arrête.

  banc_rendu_partiel.py --station BIN --faux-recepteur BIN --sortie FICHIER.json [--duree 180] [--pages accueil,…]
Lancé par « make banc-vigie-rendu-partiel SORTIE=… »."""
import argparse
import json
import runpy
import subprocess
import sys
from pathlib import Path

ICI = Path(__file__).resolve().parent
RACINE = ICI.parent.parent.parent


def tableau(j):
    v = lambda x: '—' if x is None else str(x)  # noqa: E731
    lignes = ['| Page | Premier affichage (ms) | Total (ms) | Redessins complets | Nœuds remplacés | Graphiques rafraîchis | Sauts | Focus perdu | Saisie perdue | Volets refermés |',
              '| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |']
    for p in j['pages']:
        lignes.append(f"| {p['page']} | {v(p.get('premier_ms'))} | {v(p.get('total_ms'))} | {v(p.get('complets'))} | {v(p.get('remplaces'))} | "
                      f"{v(p.get('graphes')) if p.get('depart', {}).get('svg') else '—'} | {v(p.get('sauts'))} | {v(p.get('focus_perdu'))} | "
                      f"{v(p.get('saisie_perdue'))} | {v(p.get('volets_refermes'))} |")
    lignes += ['', f"Erreurs de script : {len(j['erreurs'])}"]
    return '\n'.join(lignes)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n', 1)[0])
    ap.add_argument('--station', required=True)
    ap.add_argument('--faux-recepteur', required=True)
    ap.add_argument('--sortie', required=True, help='fichier JSON des résultats')
    ap.add_argument('--duree', default='180', help='secondes ouvertes (180 selon le protocole)')
    ap.add_argument('--pages', help='seulement ces pages (accueil,etat-ciel,…)')
    a = ap.parse_args()
    e = runpy.run_path(str(ICI / 'essai_vigie_station.py'))
    st = e['Station'](str(Path(a.station).resolve()), str(Path(a.faux_recepteur).resolve()), ['toit', 'mat'])
    sortie = Path(a.sortie).resolve()
    sortie.parent.mkdir(parents=True, exist_ok=True)
    try:
        cmd = ['node', str(RACINE / 'scripts' / 'banc-station-vigie-rendu-partiel.cjs'), '--station', st.url,
               '--sortie', str(sortie), '--duree', str(a.duree)]
        if a.pages:
            cmd += ['--pages', a.pages]
        code = subprocess.run(cmd, cwd=RACINE).returncode
    finally:
        st.arreter()
    if code != 0:
        sys.exit(f'mesure arrêtée (code {code})')
    j = json.loads(sortie.read_text())
    md = tableau(j)
    sortie.with_suffix('.md').write_text(md + '\n')
    print(md)


if __name__ == '__main__':
    main()

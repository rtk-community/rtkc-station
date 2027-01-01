#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Tâches de la CI de la Station, lues dans c_port/Makefile (station.yml, tâche « modules »).

Chaque contrôle (normes, test, asan, valgrind) est découpé en parts jouées en même temps ; le fuzz a
une tâche par module. Les modules viennent du Makefile : un module ajouté est contrôlé sans toucher
ce fichier (il rejoint la première part). Échoue si une cible de make manquait à une part.

    python3 -I tools/modules_station.py      écrit « preuves=… » et « fuzz=… » (JSON)
    python3 -I tools/modules_station.py --essai   essais du découpage
"""
import json
import re
import subprocess
import sys
from pathlib import Path

CONTROLES = ('normes', 'test', 'asan', 'valgrind')
# Mesures de la CI du 31/12/2026 : réunis, chaines, diag, appairage et majour prenaient 88 min pour
# « test », presque la limite de 90 min de station.yml ; chaines seul en prend 65.
PARTS = (('cli', 'antennes', 'osnma', 'position'),
         ('socle', 'reseau', 'rinex', 'miseenroute'),
         ('chaines',),
         ('diag', 'appairage', 'majour', 'pride'))


def prerequis(cible):
    """Prérequis d'une cible, lus dans la base de règles de make (rien n'est lancé)."""
    r = subprocess.run(['make', '-s', '-C', str(Path(__file__).resolve().parent.parent / 'c_port'),
                        '-p', '-q', cible], capture_output=True, text=True, check=False)
    for ligne in r.stdout.splitlines():
        m = re.fullmatch(re.escape(cible) + r':(?!=)\s*(.*)', ligne)
        if m and m.group(1):
            return m.group(1).split('|')[0].split()
    return []


def decouper(controle, directs, modules):
    """Parts d'un contrôle : [{nom, cibles}] ; `directs`, prérequis du contrôle hors modules."""
    prefixe = f'{controle}-station-'
    courts = [m.removeprefix(prefixe) for m in modules]
    inconnus = [m for m in courts if not any(m in p for p in PARTS)]
    parts = []
    for i, p in enumerate(PARTS):
        c = [prefixe + m for m in courts if m in p or (i == 0 and m in inconnus)]
        if i == 0:
            c = list(directs) + c
        if c:
            parts.append({'nom': f'{controle} {i + 1}', 'cibles': ' '.join(c)})
    faites = ' '.join(p['cibles'] for p in parts).split()
    if sorted(faites) != sorted([*directs, *modules]):
        raise SystemExit(f'{controle} : cibles oubliées ou en double ({faites})')
    return parts


def principal():
    preuves = []
    for c in CONTROLES:
        tete, modules = prerequis(c), prerequis(f'{c}-station')
        if f'{c}-station' not in tete or len(modules) < 2 or any(not m.startswith(f'{c}-station-') for m in modules):
            raise SystemExit(f'{c} : prérequis inattendus dans c_port/Makefile ({tete} ; {modules})')
        preuves += decouper(c, [x for x in tete if x != f'{c}-station'], modules)
    fuzz = sorted(x for x in prerequis('fuzz-station') if re.fullmatch(r'fuzz-station-[a-z]+', x))
    if len(fuzz) < 2:
        raise SystemExit(f'fuzz-station : modules introuvables ({fuzz})')
    print('preuves=' + json.dumps(preuves))
    print('fuzz=' + json.dumps(fuzz))


def essai():
    """Un module inconnu rejoint la première part ; une cible en double est refusée."""
    m = [f'test-station-{x}' for p in PARTS for x in p] + ['test-station-nouveau']
    parts = decouper('test', ['controle-version-station'], m)
    toutes = ' '.join(p['cibles'] for p in parts).split()
    assert sorted(toutes) == sorted(['controle-version-station', *m])
    assert 'test-station-nouveau' in parts[0]['cibles'].split()
    assert parts[0]['cibles'].startswith('controle-version-station ')
    assert [p['nom'] for p in decouper('asan', [], ['asan-station-socle', 'asan-station-diag'])] == ['asan 2', 'asan 4']
    PARTS_ORIGINE = PARTS
    globals()['PARTS'] = (*PARTS, ('cli',))
    try:
        decouper('test', [], m)
    except SystemExit:
        pass
    else:
        raise AssertionError('une cible en double devait être refusée')
    finally:
        globals()['PARTS'] = PARTS_ORIGINE
    assert prerequis('cible-qui-n-existe-pas') == []
    print('découpage : essais réussis')


if __name__ == '__main__':
    sys.exit(essai() if sys.argv[1:] == ['--essai'] else principal())

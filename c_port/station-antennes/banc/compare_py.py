#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Banc de comparaison de la lecture ANTEX en C (st_antex.c, outil atx_liste) avec la référence
tools/antennes_igs.py (fonction `antennes`), sur les mêmes fichiers fabriqués : ANTEX 1.4 et 2.0
bien formés, puis altérés (octets changés, ajoutés, retirés, lignes coupées), puis quelconques.

Pour chaque fichier :
  - Python échoue (ValueError d'une ligne NORTH / EAST / UP retenue) <=> le C rend ST_ATX_NOMBRE ;
  - le C rend ST_ATX_NOMBRE_STRICT seulement si la ligne qu'il désigne porte un nombre que Python
    lit mais que le C refuse (inf, nan, « _ », dépassement) ;
  - sinon, mêmes noms retenus avec G01 et mêmes décalages au bit près (après round(x, 2)), à
    l'écart voulu près : un nom hors ASCII imprimable gardé par Python est écarté par le C ;
  - les noms que le C garde sans G01 sont des antennes de récepteur génériques que Python laisse
    de côté faute de G01 ; les antennes individuelles et de satellite sont les mêmes des deux côtés
    (comptes refaits ici avec la même découpe que Python).

Aucune donnée réelle : tout est fabriqué ici, graine fixe. Usage :
    python3 -I banc/compare_py.py <atx_liste> <racine du dépôt> [nombre de cas]
"""
import importlib.util
import json
import math
import os
import random
import struct
import subprocess
import sys
import tempfile

OUTIL, RACINE = sys.argv[1], sys.argv[2]
NB = int(sys.argv[3]) if len(sys.argv) > 3 else 20000

_spec = importlib.util.spec_from_file_location('antennes_igs', os.path.join(RACINE, 'tools/antennes_igs.py'))
ref = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ref)

SAT = ('BLOCK', 'GLONASS', 'BEIDOU', 'GALILEO', 'QZSS', 'IRNSS')
# Codes de st_atx_err
OK, NOMBRE, NOMBRE_STRICT, TROP = 0, 3, 4, 5


def comptes(texte):
    """Comptes des lignes TYPE / SERIAL NO, découpe de tools/antennes_igs.py."""
    ind = sat = 0
    gen = set()
    for ligne in texte.splitlines():
        if ligne[60:].strip() != 'TYPE / SERIAL NO':
            continue
        nom, serie = ligne[0:20], ligne[20:40].strip()
        if nom.startswith(SAT):
            sat += 1
        elif serie:
            ind += 1
        elif nom.rstrip():
            gen.add(nom.rstrip())
    return ind, sat, gen


def lisible(nom):
    return all(0x20 <= ord(c) <= 0x7e for c in nom)


def py_seul(tok):
    """Nombre lu par float() mais refusé par le C (inf, nan, « _ », infini)."""
    try:
        x = float(tok)
    except ValueError:
        return False
    return '_' in tok or not math.isfinite(x)


def bits(x):
    return struct.pack('<d', float(x))


# ---- Fabrication des fichiers ----------------------------------------------------------------
def nombre(r):
    c = r.random()
    if c < 0.6:
        return f'{r.uniform(-200, 200):10.2f}'
    if c < 0.75:
        return f'{r.uniform(-1, 1) * 10 ** r.randint(-5, 5):.{r.randint(0, 6)}f}'
    if c < 0.85:
        return r.choice(['+1.', '.5', '-.25e1', '1E2', '2.675', '0.125', '-0.001', '1e-400', '1e400', '-0'])
    if c < 0.92:
        return r.choice(['inf', '-nan', '1_0', '1__0', '_1', '1e', 'x', '0x10', '.', '1.2.3', 'Infinity'])
    return f'{r.randint(-99999, 99999)}'


def nom_antenne(r):
    c = r.random()
    if c < 0.08:
        return r.choice(SAT) + r.choice(['', ' IIR-M', '-2', ' K1'])
    base = ''.join(r.choice('ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-+/') for _ in range(r.randint(1, 15)))
    rad = r.choice(['NONE', 'LEIT', 'SCIS', 'TZGD', '', 'SPKE'])
    nom = f'{base:16s}{rad}' if rad else base
    if c > 0.97:
        nom = nom[:5] + r.choice(['\t', '\x1f', '\xe9', '\x00', 'é']) + nom[5:]
    return nom[:20]


FINS = ['\n', '\r\n', '\r']


def rec(txt, lab):
    return f'{txt:60s}{lab}'


def fichier(r, noms):
    version = r.choice(['     1.4', '     2.0', '     1.4', '     2.0', '     1.3', '     3.0'])
    fin = r.choice(FINS)
    lignes = [rec(f'{version}            M', 'ANTEX VERSION / SYST'), rec('A', 'PCV TYPE / REFANT')]
    if r.random() < 0.7:
        lignes.append(rec(f'# igs20_{r.randint(2000, 2999)}.atx', 'COMMENT'))
    lignes.append(rec('', 'END OF HEADER'))
    for _ in range(r.randint(0, 12)):
        nom = r.choice(noms) if noms and r.random() < 0.3 else nom_antenne(r)
        noms.append(nom)
        serie = r.choice(['', '', '', f'{r.randint(1, 99999)}', 'G05', 'E201'])
        lignes.append(rec('', 'START OF ANTENNA'))
        lignes.append(rec(f'{nom:20s}{serie:20s}', 'TYPE / SERIAL NO'))
        lignes.append(rec('ROBOT               Geo++ GmbH           0    01-JAN-20', 'METH / BY / # / DATE'))
        for fq in r.sample(['G01', 'G02', 'R01', 'E01', 'C01'], r.randint(0, 4)):
            lignes.append(rec(f'   {fq}', 'START OF FREQUENCY'))
            lignes.append(rec(' '.join(nombre(r) for _ in range(r.choice([3, 3, 3, 3, 2, 4]))), 'NORTH / EAST / UP'))
            lignes.append('   NOAZI    0.00   -0.10   -0.30')
            lignes.append(rec(f'   {fq}', 'END OF FREQUENCY'))
        if r.random() < 0.95:
            lignes.append(rec('', 'END OF ANTENNA'))
    return (fin.join(lignes) + fin).encode('latin-1', 'replace')


def altere(r, b):
    b = bytearray(b)
    for _ in range(r.randint(1, 8)):
        c = r.random()
        if not b:
            break
        i = r.randrange(len(b))
        if c < 0.4:
            b[i] = r.choice([r.randrange(256), 0x0b, 0x0c, 0x1c, 0x1d, 0x1e, 0x1f, 0x09, 0x0d, 0x0a, 0x20, 0x5f, 0x80])
        elif c < 0.7:
            del b[i:i + r.randint(1, 40)]
        elif c < 0.9:
            b[i:i] = bytes(r.randrange(256) for _ in range(r.randint(1, 10)))
        else:
            b = b[:i]
    return bytes(b)


def cas():
    # Fichier ANTEX d'essai du dépôt, de la même forme que l'extrait NGS de l'antenne du poste d’essai (retiré :
    # licence non lisible à la source), valeurs inventées ; se termine par un « START OF ANTENNA » de
    # trop : lu, puis refusé comme tronqué par la vérification du format.
    with open(os.path.join(RACINE, 'tests/donnees/antenne-fictive.atx'), 'rb') as h:
        yield h.read()
    r = random.Random(20261214)
    noms = []
    for k in range(NB):
        if k % 10 < 6:
            yield fichier(r, noms)
        elif k % 10 < 9:
            yield altere(r, fichier(r, noms))
        else:
            yield bytes(r.randrange(256) for _ in range(r.randint(0, 400)))
        if len(noms) > 200:
            del noms[:100]


# ---- Comparaison -----------------------------------------------------------------------------
def compare(b, c):
    texte = b.decode('ascii', 'replace')
    try:
        p = ref.antennes(texte)
        perr = None
    except ValueError as e:
        p, perr = None, e
    if perr is not None:
        return 'python-erreur' if c['lire'] == NOMBRE else f'Python échoue ({perr}), C rend {c["lire"]}'
    if c['lire'] == NOMBRE_STRICT:
        lignes = texte.splitlines()
        toks = lignes[c['ligne'] - 1][0:30].split() if 0 < c['ligne'] <= len(lignes) else []
        return 'ecart-strict' if any(py_seul(t) for t in toks) else f'NOMBRE_STRICT sans raison, ligne {c["ligne"]}'
    if c['lire'] == TROP:
        return 'trop' if len(comptes(texte)[2]) > 20000 else 'TROP_DANTENNES sans raison'
    if c['lire'] != OK:
        return f'C rend {c["lire"]}, Python lit'
    attendu = {k: v for k, v in p.items() if lisible(k)}
    cg01 = {n: v for n, v in c['antennes'] if v is not None}
    if set(cg01) != set(attendu):
        return f'noms G01 : C seul {sorted(set(cg01) - set(attendu))[:3]}, Python seul {sorted(set(attendu) - set(cg01))[:3]}'
    for k, v in attendu.items():
        if [bits(x) for x in v] != [bits(x) for x in cg01[k]]:
            return f'décalage de {k!r} : Python {v}, C {cg01[k]}'
    ind, sat, gen = comptes(texte)
    if (c['individuelles'], c['satellites']) != (ind, sat):
        return f'comptes : C {c["individuelles"]}/{c["satellites"]}, attendu {ind}/{sat}'
    for n, v in c['antennes']:
        if v is None and (n in p or n not in gen):
            return f'nom sans G01 {n!r} inattendu'
    illis = {k for k in gen if not lisible(k)}
    if len(illis) != c['illisibles']:
        return f'illisibles : C {c["illisibles"]}, attendu {len(illis)}'
    if {n for n, _ in c['antennes']} != {k for k in gen if lisible(k)}:
        return 'génériques lisibles différents'
    if [n for n, _ in c['antennes']] != sorted(n for n, _ in c['antennes']):
        return 'ordre'
    return 'ok'


def main():
    bilan = {}
    erreurs = []
    lot = 500
    with tempfile.TemporaryDirectory(prefix='atx-banc-') as d:
        tous = list(cas())
        for deb in range(0, len(tous), lot):
            chemins = []
            for i, b in enumerate(tous[deb:deb + lot]):
                f = os.path.join(d, f'{deb + i}.atx')
                with open(f, 'wb') as h:
                    h.write(b)
                chemins.append(f)
            sortie = subprocess.run([*OUTIL.split(), *chemins], check=True, capture_output=True, text=True).stdout
            for i, ligne in enumerate(sortie.splitlines()):
                c = json.loads(ligne, parse_int=float)
                for k in ('lire', 'ligne', 'verif', 'individuelles', 'satellites', 'illisibles', 'sans_g01'):
                    c[k] = int(c[k])
                v = compare(tous[deb + i], c)
                cle = v if v in ('ok', 'python-erreur', 'ecart-strict', 'trop') else 'ÉCART'
                if cle == 'ok':
                    cle = f'ok (vérification du format : {c["verif"]})'
                bilan[cle] = bilan.get(cle, 0) + 1
                if cle == 'ÉCART':
                    erreurs.append((deb + i, v))
            for f in chemins:
                os.remove(f)
    for k in sorted(bilan):
        print(f'  {k} : {bilan[k]}')
    print(f'{len(tous)} fichiers comparés, {len(erreurs)} écart(s)')
    for i, v in erreurs[:10]:
        print(f'  cas {i} : {v}')
    return 1 if erreurs else 0


if __name__ == '__main__':
    sys.exit(main())

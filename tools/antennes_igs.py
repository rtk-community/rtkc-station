#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Référence des essais de la lecture ANTEX de la Station C (c_port/station-antennes/) : noms
des antennes de récepteur de l'IGS lus dans un fichier ANTEX (igs20.atx, publié par l'IGS).

Pour chaque antenne de récepteur (type et radôme, 20 caractères, sans numéro de série), le
décalage du centre de phase de la fréquence G01 (nord, est, haut, en mm). Les antennes de
satellite et les calibrations individuelles (avec un numéro de série) sont laissées de côté.

La Station ne livre plus d'extrait de ce fichier (l'ancien crates/station-core/src/ui/
antennes-igs.js est retiré, docs/publication/reponse-igs.md) : elle télécharge le fichier de
l'IGS quand l'utilisateur l'allume. Ce script ne sert plus qu'aux essais (banc/compare_py.py,
banc/telechargement.py, scripts/test-station-antennes-igs.cjs) ; sa sortie n'est pas à commiter.

    python3 -I tools/antennes_igs.py fichier.atx
"""
import hashlib
import json
import sys


def antennes(texte):
    out = {}
    typ = None
    freq = None
    for ligne in texte.splitlines():
        lab = ligne[60:].strip()
        if lab == 'START OF ANTENNA':
            typ, freq = None, None
        elif lab == 'TYPE / SERIAL NO':
            nom, serie = ligne[0:20], ligne[20:40].strip()
            # Antenne de récepteur générique : pas de numéro de série, pas un satellite.
            typ = None if serie or nom.startswith(('BLOCK', 'GLONASS', 'BEIDOU', 'GALILEO', 'QZSS', 'IRNSS')) else nom.rstrip()
        elif lab == 'START OF FREQUENCY':
            freq = ligne[3:6]
        elif lab == 'NORTH / EAST / UP' and typ and freq == 'G01' and typ not in out:
            n, e, h = (float(x) for x in ligne[0:30].split())
            out[typ] = [round(n, 2), round(e, 2), round(h, 2)]
        elif lab == 'END OF ANTENNA':
            typ = None
    return out


def main():
    brut = open(sys.argv[1], 'rb').read()
    table = antennes(brut.decode('ascii', 'replace'))
    empreinte = hashlib.sha256(brut).hexdigest()
    print('/*')
    print(' * Antennes de récepteur de l\'IGS (type et radôme, décalage du centre de phase G01 en mm,')
    print(' * nord, est, haut), tirées de igs20.atx par tools/antennes_igs.py. Ne pas modifier à la main.')
    print(f' * Source : igs20.atx, SHA-256 {empreinte}, {len(table)} antennes.')
    print(' */')
    print('window.RtkcAntennesIGS = ' + json.dumps(dict(sorted(table.items())), separators=(',', ':')) + ';')


if __name__ == '__main__':
    main()

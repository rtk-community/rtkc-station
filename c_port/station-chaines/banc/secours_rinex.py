#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Enregistrement RINEX pendant un secours par une base voisine, avec la vraie Station C.

    python3 -I secours_rinex.py --station <rtkc-station> --faux-recepteur <faux_recepteur>

Tout tourne sur 127.0.0.1. La chaîne P lit son récepteur et passe à la chaîne voisine V quand il se tait ; elle
enregistre en RINEX. Le récepteur de P est coupé, puis revient : les fichiers de la partie 1 doivent porter
l'antenne et la position de P, ceux de la partie 2 celles de V, et la partie 3, encore ouverte, celles de P.

Code de sortie : 0 si tout est conforme, 1 sinon. Durée : une minute environ."""
import argparse
import glob
import gzip
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time

HOTE = '127.0.0.1'
STATIONS = {'P': ('ANTENNE-PRINCIPALE', 'S-PRINCIPALE', (4201000.0, 168000.0, 4780000.0), 100),
            'V': ('ANTENNE-VOISINE', 'S-VOISINE', (4205000.0, 170000.0, 4775500.0), 300)}


def port():
    with socket.socket() as s:
        s.bind((HOTE, 0))
        return s.getsockname()[1]


def attendre(quoi, condition, delai):
    fin = time.monotonic() + delai
    while time.monotonic() < fin:
        v = condition()
        if v:
            return v
        time.sleep(0.3)
    raise SystemExit(f'ÉCART : {quoi}, pas vu en {delai} s')


def chaine(cid, entrees, reste=''):
    antenne, serie, xyz, numero = STATIONS[cid]
    return (f'[[pipeline]]\nid = "{cid}"\nfailover_after_s = 5\n[pipeline.station]\nstation_id = {numero}\n'
            f'ecef = [{xyz[0]}, {xyz[1]}, {xyz[2]}]\nantenna = "{antenne}"\nantenna_serial = "{serie}"\n'
            + ''.join(f'[[pipeline.input]]\n{e}\n' for e in entrees) + reste)


def verifier(texte, cid):
    """Écarts d'un en-tête RINEX : antenne, numéro de série et position de la base `cid`."""
    antenne, serie, xyz, _ = STATIONS[cid]
    lignes = {l[60:].strip(): l[:60] for l in texte.split('END OF HEADER')[0].splitlines()}
    ant, pos = lignes.get('ANT # / TYPE', ''), lignes.get('APPROX POSITION XYZ', '').split()
    e = [] if antenne in ant and serie in ant else [f'antenne « {ant.strip()} »']
    if len(pos) != 3 or any(abs(float(a) - b) > 0.001 for a, b in zip(pos, xyz)):
        e.append(f'position {pos}')
    if '\n> ' not in texte:
        e.append('aucune époque')
    return e


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--station', required=True)
    a.add_argument('--faux-recepteur', required=True)
    o = a.parse_args()
    if 3600 - time.time() % 3600 < 180:  # l'essai tient dans une seule heure RINEX
        time.sleep(3602 - time.time() % 3600)
    dossier, procs, ecarts = tempfile.mkdtemp(prefix='secours-rinex-'), [], []
    pp, pv, api = port(), port(), port()

    def lancer(cmd, **k):
        procs.append(subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=k.pop('stderr', subprocess.DEVNULL), **k))
        return procs[-1]

    def partie(n):
        motif = f'_01H{"-" + str(n) if n > 1 else ""}_*_MO.rnx.gz'
        return glob.glob(os.path.join(dossier, 'rinex', '*', '*' + motif))
    try:
        toml = (f'[station]\nname = "essai"\n[api]\nlisten = "{HOTE}:{api}"\n'
                + chaine('P', [f'kind = "tcp"\naddress = "{HOTE}:{pp}"', 'kind = "chain"\nid = "V"'],
                         '[[pipeline.output]]\nkind = "rinex"\ndir = "rinex"\nperiod = "hourly"\ninterval_s = 1\ngzip = true\n'
                         'hatanaka = false\n')
                + chaine('V', [f'kind = "tcp"\naddress = "{HOTE}:{pv}"']))
        chemin = os.path.join(dossier, 'station.toml')
        with open(chemin, 'w', encoding='utf-8') as f:
            f.write(toml)
        os.chmod(chemin, 0o600)
        recepteur = lancer([os.path.abspath(o.faux_recepteur), 'rtcm', '11', str(pp)])
        with open(os.path.join(dossier, 'journal'), 'wb') as j:
            # Le banc vérifie les trois en-têtes RINEX. L'attente de l'heure en début
            # de semaine GPS ne doit pas dépendre de la synchronisation de l'hôte.
            station = lancer([os.path.abspath(o.station), '--config', chemin], cwd=dossier, stderr=j,
                             env=dict(os.environ, ST_HORLOGE_ETAT='synchro'))

        def tampon(n):
            t = glob.glob(os.path.join(dossier, 'rinex', '*', f'.spool-*{"-" + str(n) if n > 1 else ""}.rtcm'))
            return [x for x in t if (os.path.basename(x).count('-') == 2) is (n > 1) and os.path.getsize(x) > 4000]
        attendre('partie 1 commencée', lambda: tampon(1), 60)
        # La base voisine arrive ensuite : au démarrage, la chaîne prend la première entrée qui donne des mesures.
        lancer([os.path.abspath(o.faux_recepteur), 'rtcm', '12', str(pv)])
        recepteur.terminate()
        attendre('partie 1 publiée au passage en secours', lambda: partie(1), 60)
        attendre('partie 2 commencée', lambda: tampon(2), 60)
        lancer([os.path.abspath(o.faux_recepteur), 'rtcm', '11', str(pp)])
        attendre('partie 2 publiée au retour du récepteur', lambda: partie(2), 90)
        t3 = attendre('partie 3 commencée', lambda: tampon(3), 60)
        for n, cid in ((1, 'P'), (2, 'V')):
            with gzip.open(partie(n)[0], 'rt', encoding='ascii') as f:
                ecarts += [f'partie {n} : {e}, au lieu de la chaîne {cid}' for e in verifier(f.read(), cid)]
        with open(t3[0][:-5] + '.meta', encoding='utf-8') as f:
            m = json.load(f)
        if m.get('antenna') != STATIONS['P'][0] or m.get('voisine'):
            ecarts.append(f'partie 3 : {m}')
        if glob.glob(os.path.join(dossier, 'rinex', '*', '*-4*')):
            ecarts.append('plus de trois parties pour un aller et retour')
        station.send_signal(signal.SIGTERM)
        if station.wait(60) != 0:
            ecarts.append(f'la Station s\'est arrêtée avec le code {station.returncode}')
        if ecarts:
            with open(os.path.join(dossier, 'journal'), encoding='utf-8', errors='replace') as f:
                print(''.join(f.readlines()[-40:]))
    finally:
        for p in procs:
            if p.poll() is None:
                p.terminate()
        for p in procs:
            try:
                p.wait(15)
            except subprocess.TimeoutExpired:
                p.kill()
        shutil.rmtree(dossier, ignore_errors=True)
    for e in ecarts:
        print('ÉCART', e)
    print(f'secours et RINEX : 3 parties, {len(ecarts)} écart(s)')
    return 1 if ecarts else 0


if __name__ == '__main__':
    sys.exit(main())

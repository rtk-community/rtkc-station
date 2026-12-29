#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Arrêt et reprise d'un enregistrement depuis la page, avec la vraie Station C.

    python3 -I arret_enregistrement.py --station <rtkc-station> --faux-recepteur <faux_recepteur>

Tout tourne sur 127.0.0.1. Le récepteur alimente un enregistrement RINEX, un enregistrement RTCM brut et une
sortie de diffusion qu'un client lit sans arrêt. Vérifie : la diffusion garde la même connexion et toutes ses
époques pendant l'arrêt et la reprise ; le fichier RINEX en cours est complet jusqu'à l'arrêt, même si la
Station s'éteint aussitôt ; les fichiers gardés ne bougent pas ; le choix tient après un redémarrage et après
un autre réglage ; la reprise ne touche pas au fichier déjà commencé.

Code de sortie : 0 si tout est conforme, 1 sinon. Durée : une minute environ."""
import argparse
import datetime
import glob
import gzip
import hashlib
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request

HOTE = '127.0.0.1'
ecarts = []


def verifier(cond, quoi):
    print(('ok    ' if cond else 'ÉCART ') + quoi, flush=True)
    if not cond:
        ecarts.append(quoi)


def port():
    with socket.socket() as s:
        s.bind((HOTE, 0))
        return s.getsockname()[1]


def attendre(quoi, condition, delai=40):
    fin = time.monotonic() + delai
    while time.monotonic() < fin:
        v = condition()
        if v:
            return v
        time.sleep(0.2)
    raise SystemExit(f'ÉCART : {quoi}, pas vu en {delai} s')


class Rover(threading.Thread):
    """Client de la diffusion : heure de chaque époque GPS (1077) reçue, et fin de la connexion."""

    def __init__(self, p):
        super().__init__(daemon=True)
        self.p, self.epoques, self.coupee, self.finir = p, [], None, False

    def run(self):
        b = b''
        with socket.create_connection((HOTE, self.p), 5) as s:
            s.settimeout(1)
            while not self.finir:
                try:
                    d = s.recv(65536)
                except TimeoutError:
                    continue
                except OSError:
                    d = b''
                if not d:
                    self.coupee = time.time()
                    return
                b += d
                while len(b) >= 6:
                    if b[0] != 0xD3:
                        b = b[1:]
                        continue
                    n = ((b[1] & 3) << 8) + b[2] + 6
                    if len(b) < n:
                        break
                    if n > 14 and (b[3] << 4) + (b[4] >> 4) == 1077:
                        ms = int.from_bytes(b[6:10], 'big') >> 2
                        if not self.epoques or self.epoques[-1] != ms:
                            self.epoques.append(ms)
                    b = b[n:]

    def trous(self):
        e = self.epoques
        return [(a, b) for a, b in zip(e, e[1:]) if (b - a) % 604800000 != 1000]


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--station', required=True)
    a.add_argument('--faux-recepteur', required=True)
    o = a.parse_args()
    if 3600 - time.time() % 3600 < 150:  # l'essai tient dans une seule heure RINEX
        time.sleep(3602 - time.time() % 3600)
    dossier, procs = tempfile.mkdtemp(prefix='arret-enregistrement-'), []
    pr, pt, api = port(), port(), port()
    chemin, journal = os.path.join(dossier, 'station.toml'), os.path.join(dossier, 'journal')

    def lancer(cmd, **k):
        procs.append(subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=k.pop('stderr', subprocess.DEVNULL), **k))
        return procs[-1]

    def station():
        with open(journal, 'ab') as j:
            p = lancer([os.path.abspath(o.station), '--config', chemin], cwd=dossier, stderr=j,
                       env=dict(os.environ, ST_HORLOGE_ETAT='synchro', STATION_RCLONE='/absent/rclone',
                                STATION_LOCAL_NETWORKS='127.0.0.0/8'))
        attendre('la Station répond', lambda: lire('/api/status'))
        return p

    def lire(route):
        try:
            with urllib.request.urlopen(f'http://{HOTE}:{api}{route}', timeout=5) as r:
                return json.load(r)
        except OSError:
            return None

    def ecrire(route, corps):
        r = urllib.request.Request(f'http://{HOTE}:{api}{route}', json.dumps(corps).encode(),
                                   {'Content-Type': 'application/json'})
        try:
            with urllib.request.urlopen(r, timeout=10) as x:
                return x.status, json.load(x)
        except urllib.error.HTTPError as e:
            return e.code, e.read().decode('utf-8', 'replace')

    def marche(index, oui):
        return {'op': 'output_enable', 'pipeline': 'base', 'index': index, 'enabled': oui}

    def etat(i):
        s = lire('/api/status')
        return s and s['pipelines'][0]['outputs'][i]['state']

    def fichiers(motif):
        return sorted(glob.glob(os.path.join(dossier, motif)))

    def rinex(partie=1):
        return fichiers(f'rinex/{jour}/*_01H{"-" + str(partie) if partie > 1 else ""}_*_MO.rnx.gz')

    def tampons():
        return fichiers('rinex/*/.spool-*.rtcm')

    def epoques(f):
        with gzip.open(f, 'rt', encoding='ascii') as x:
            return [datetime.datetime.strptime(m.group(1), '%Y %m %d %H %M %S').replace(tzinfo=datetime.timezone.utc)
                    .timestamp() for m in re.finditer(r'^> (\d{4} \d\d \d\d \d\d \d\d [ \d]\d)\.', x.read(), re.M)]

    def somme(f):
        with open(f, 'rb') as x:
            return hashlib.sha256(x.read()).hexdigest()

    def complet(f, depuis=0):
        """Toutes les époques reçues par le rover depuis la `depuis`-ième jusqu'à l'instant de l'arrêt (`vues`),
        l'époque en cours exceptée, sont dans le fichier."""
        ici = {int(x - 315964800) % 604800 * 1000 for x in epoques(f)}
        attendues = vues[depuis:-1]
        absentes = [x for x in attendues if x not in ici]
        if absentes or len(attendues) < 5:
            print(f'{len(attendues)} époques attendues, absentes : {absentes}')
        return len(attendues) >= 5 and not absentes
    try:
        with open(chemin, 'w', encoding='utf-8') as f:
            f.write(f'[station]\nname = "essai"\n[api]\nlisten = "{HOTE}:{api}"\n[[pipeline]]\nid = "base"\n'
                    f'[pipeline.station]\nstation_id = 7\n[[pipeline.input]]\nkind = "tcp"\naddress = "{HOTE}:{pr}"\n'
                    f'[[pipeline.output]]\nkind = "tcp_server"\nlisten = "{HOTE}:{pt}"\n'
                    '[[pipeline.output]]\nkind = "rinex"\ndir = "rinex"\nversion = "3.04"\nperiod = "hourly"\n'
                    'interval_s = 1\nkeep_days = 7\ngzip = true\nhatanaka = false\n'
                    '[[pipeline.output]]\nkind = "file"\ndir = "brut"\nkeep_days = 7\n')
        os.chmod(chemin, 0o600)
        lancer([os.path.abspath(o.faux_recepteur), 'rtcm', '11', str(pr)])
        s = station()
        jour = time.strftime('%Y%m%d', time.gmtime())
        attendre('enregistrements commencés', lambda: tampons() and os.path.getsize(tampons()[0]) > 20000 and
                 fichiers('brut/*/*.rtcm3'))
        # Vieux jour posé pendant la marche : la purge du démarrage est passée.
        vieux = os.path.join(dossier, 'rinex', time.strftime('%Y%m%d', time.gmtime(time.time() - 40 * 86400)))
        os.makedirs(vieux)
        with open(os.path.join(vieux, 'ANCIEN.rnx'), 'w', encoding='ascii') as f:
            f.write('garde\n')
        rover = Rover(pt)
        rover.start()
        attendre('diffusion reçue', lambda: len(rover.epoques) > 5)

        # Un seul enregistrement arrêté : l'autre continue.
        vues = list(rover.epoques)
        code, r = ecrire('/api/settings/apply', {'change': marche(1, False)})
        verifier(code == 200 and r['applied'] is True and r['restart_in_s'] == 0, f'arrêt appliqué sans redémarrage ({code})')
        f1 = attendre('fichier RINEX publié à l\'arrêt', lambda: rinex() and not tampons() and rinex(), 15)[0]
        verifier(complet(f1), 'fichier RINEX lisible, sans trou, complet jusqu\'à l\'arrêt')
        attendre('fichier fermé : enregistrement dit arrêté', lambda: etat(1) == 'disabled', 5)
        verifier(etat(2) == 'writing', 'RINEX arrêté, RTCM brut toujours en marche')
        verifier((lire('/api/vigie') or {}).get('recording_days') == [], 'aucune journée en cours annoncée')
        brut = fichiers('brut/*/*.rtcm3')[0]
        code, r = ecrire('/api/vigie/settings/apply', {'changes': [marche(2, False)]})
        verifier(code == 200 and etat(2) == 'disabled', 'RTCM brut arrêté à son tour, sans redémarrage')
        s1, taille = somme(f1), os.path.getsize(brut)
        time.sleep(3)
        verifier(somme(f1) == s1 and os.path.getsize(brut) == taille and not tampons(), 'arrêté : plus rien ne s\'écrit')
        verifier(os.path.exists(os.path.join(vieux, 'ANCIEN.rnx')), 'arrêté : les fichiers gardés ne bougent pas')
        with open(chemin, encoding='utf-8') as f:
            verifier(f.read().count('enabled = false') == 2, 'station.toml : enabled = false, rien de nouveau')

        # Reprise des deux à la fois.
        code, r = ecrire('/api/vigie/settings/apply', {'changes': [marche(1, True), marche(2, True)]})
        verifier(code == 200 and r['restart_in_s'] == 0, f'reprise appliquée sans redémarrage ({code})')
        attendre('la suite est enregistrée à part', lambda: [x for x in tampons() if x.endswith('-2.rtcm') and
                                                            os.path.getsize(x) > 8000])
        verifier(somme(f1) == s1, 'reprise : le fichier déjà commencé est intact')
        attendre('RTCM brut repris dans le même fichier', lambda: os.path.getsize(brut) > taille)
        attendre('règle des jours gardés appliquée à la reprise', lambda: not os.path.exists(vieux))
        verifier(etat(1) == 'writing' and etat(2) == 'writing', 'les deux enregistrements sont en marche')

        # Arrêt puis reprise aussitôt, avant la fin de la publication.
        for oui in (False, True, False, True):
            code, r = ecrire('/api/settings/apply', {'change': marche(1, oui)})
            verifier(code == 200, 'gestes rapprochés acceptés')
        attendre('enregistrement en marche après des gestes rapprochés', lambda: etat(1) == 'writing' and tampons())
        reprise = len(rover.epoques) + 3  # chaque geste peut couper l'époque en cours

        # La diffusion n'a rien vu.
        n = len(rover.epoques)
        attendre('diffusion toujours reçue', lambda: len(rover.epoques) > n + 3)
        verifier(rover.coupee is None and s.poll() is None, 'même connexion du rover, même Station du début à la fin')
        verifier(not rover.trous(), f'{len(rover.epoques)} époques diffusées à la suite, sans trou ({rover.trous()})')

        # Arrêt, puis Station éteinte brutalement aussitôt : rien n'est perdu.
        attendre('de quoi publier', lambda: len(rover.epoques) > reprise + 8)
        avant = {f: somme(f) for f in fichiers('rinex/*/*.rnx.gz')}
        vues = list(rover.epoques)
        code, r = ecrire('/api/settings/apply', {'change': marche(1, False)})
        s.kill()
        s.wait(10)
        s = station()
        attendre('tampon publié au redémarrage', lambda: not tampons(), 20)
        dernier = max(fichiers('rinex/*/*_MO.rnx.gz'), key=lambda f: epoques(f)[-1])
        verifier(complet(dernier, reprise), 'arrêt puis coupure : fichier complet jusqu\'à l\'arrêt')
        verifier(all(somme(f) == v for f, v in avant.items() if f != dernier), 'arrêt puis coupure : autres fichiers intacts')
        attendre('toujours arrêté après le redémarrage', lambda: etat(1) == 'disabled', 5)

        # Un autre réglage de l'enregistrement ne le rallume pas.
        code, r = ecrire('/api/settings/apply', {'change': {
            'op': 'recording_set', 'pipeline': 'base', 'index': 1, 'kind': 'rinex', 'dir': 'rinex', 'version': '3.04',
            'keep_days': 9, 'push': 'absent:base'}})
        verifier(code == 202 and r['restart_in_s'] == 2, 'durée changée : redémarrage annoncé, comme avant')
        verifier(s.wait(30) == 76, 'redémarrage demandé')
        s = station()
        reglage = lire('/api/settings')['pipelines'][0]['outputs'][1]
        verifier(reglage['keep_days'] == 9 and reglage['enabled'] is False and
                 attendre('enregistrement arrêté', lambda: etat(1) == 'disabled', 5),
                 'durée changée pendant l\'arrêt : l\'enregistrement reste arrêté')

        # Dépôt injoignable : une fois l'enregistrement arrêté, plus aucune erreur à signaler.
        ecrire('/api/settings/apply', {'change': marche(1, True)})
        attendre('enregistrement repris', lambda: [x for x in tampons() if os.path.getsize(x) > 8000])
        ecrire('/api/settings/apply', {'change': marche(1, False)})
        sortie = attendre('envoi en échec après l\'arrêt', lambda: [
            x for x in [lire('/api/status')['pipelines'][0]['outputs'][1]] if x.get('last_failure')])[0]
        verifier(sortie['state'] == 'disabled' and sortie['last_error'] is None, 'arrêté : aucune erreur signalée')

        # Mot de passe de la page choisi : sans connexion, l'arrêt est refusé et l'enregistrement continue.
        ecrire('/api/settings/apply', {'change': marche(1, True)})
        attendre('enregistrement en marche', lambda: etat(1) not in (None, 'disabled') and tampons())
        code, _ = ecrire('/api/login/setup', {'password': 'motdepasse-long'})
        verifier(code in (200, 204), 'mot de passe de la page créé')
        code, _ = ecrire('/api/settings/apply', {'change': marche(1, False)})
        avant = sum(os.path.getsize(x) for x in tampons())
        verifier(code == 401 and etat(1) not in (None, 'disabled') and
                 attendre('mesures toujours écrites', lambda: sum(os.path.getsize(x) for x in tampons()) > avant, 20),
                 'sans connexion : arrêt refusé, l\'enregistrement continue')
        rover.finir = True
    finally:
        for p in procs:
            if p.poll() is None:
                p.terminate()
        for p in procs:
            try:
                p.wait(15)
            except subprocess.TimeoutExpired:
                p.kill()
        if ecarts or sys.exc_info()[0]:
            with open(journal, encoding='utf-8', errors='replace') as f:
                print(''.join(f.readlines()[-40:]))
        shutil.rmtree(dossier, ignore_errors=True)
    print(f'arrêt et reprise d\'un enregistrement : {len(ecarts)} écart(s)')
    return 1 if ecarts else 0


if __name__ == '__main__':
    sys.exit(main())

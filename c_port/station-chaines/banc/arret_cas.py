#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Arrêt d'un enregistrement RINEX dans les cas difficiles, avec la vraie Station C.

    python3 -I arret_cas.py --station <rtkc-station> --faux-recepteur <faux_recepteur> [--cas NOM]

Tout tourne sur 127.0.0.1, avec un faux rclone. Cas, joués ensemble : récepteur muet après un redémarrage ;
dépôt qui ne répond plus au changement d'heure, au démarrage avec une heure en attente, pendant une reprise,
à l'arrêt de la Station et après une coupure ; heure pas encore sûre. À chaque fois : le fichier en cours est
publié et complet jusqu'à l'arrêt, rien n'est perdu, et l'état ne dit « arrêté » qu'une fois le fichier fermé.

Le changement d'heure ne s'attend pas : un relais décale l'heure des mesures reçues par la Station.
Code de sortie : 0 si tout est conforme, 1 sinon. Durée : une minute environ."""
import argparse
import datetime
import glob
import gzip
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request

HOTE = '127.0.0.1'
SEMAINE = 604800000
RCLONE = '''#!/bin/sh
# copyto SOURCE DÉPÔT:CHEMIN … : ne répond pas tant que « $FAUX/muet » existe.
echo "$3" >> "$FAUX/appels"
while [ -e "$FAUX/muet" ] && [ -r "$2" ]; do sleep 0.1; done
[ -r "$2" ] || exit 1  # la Station n'est plus là
mkdir -p "$FAUX/depot/$(dirname "${3#*:}")" && cat "$2" > "$FAUX/depot/${3#*:}"
'''


def port():
    with socket.socket() as s:
        s.bind((HOTE, 0))
        return s.getsockname()[1]


def crc24q(b):
    c = 0
    for x in b:
        c ^= x << 16
        for _ in range(8):
            c = (c << 1) ^ (0x1864CFB if c & 0x800000 else 0)
    return c & 0xFFFFFF


class Relais(threading.Thread):
    """Récepteur vu par la Station : mesures GPS du faux récepteur, décalées de `decale` ms. `epoques` : heures
    transmises, avec l'instant ; `ephemerides` : transmises ou non ; `muet` : plus rien ne passe."""

    def __init__(self, amont, decale=0, ephemerides=False):
        super().__init__(daemon=True)
        self.amont, self.decale, self.ephemerides, self.muet, self.epoques = amont, decale, ephemerides, False, []
        self.eph = {}
        self.ecoute = socket.create_server((HOTE, 0))
        self.port = self.ecoute.getsockname()[1]
        self.client = None

    def servir(self):
        while True:
            c, _ = self.ecoute.accept()
            self.client = c

    def envoyer(self, b):
        c = self.client
        if self.muet or not c:
            return False
        try:
            c.sendall(b)
            return True
        except OSError:
            self.client = None
            return False

    def run(self):
        threading.Thread(target=self.servir, daemon=True).start()
        b = b''
        with socket.create_connection((HOTE, self.amont), 10) as s:
            while d := s.recv(65536):
                b += d
                while len(b) >= 6:
                    n = ((b[1] & 3) << 8) + b[2] + 6
                    if len(b) < n:
                        break
                    self.trame(b[:n])
                    b = b[n:]

    def trame(self, f):
        t = (f[3] << 4) + (f[4] >> 4)
        if t in (1019, 1046, 1042):
            self.eph[(t, bytes(f[4:6]))] = f
        if t != 1077:
            return
        mot = int.from_bytes(f[6:11], 'big')  # 30 bits d'heure dans la semaine, puis 10 autres
        ms = ((mot >> 10) + self.decale) % SEMAINE
        # Une seule constellation : l'époque finit avec cette trame (bit « suite » à zéro).
        g = f[:6] + ((ms << 10) | (mot & 0x1FF)).to_bytes(5, 'big') + f[11:-3]
        if self.envoyer(g + crc24q(g).to_bytes(3, 'big')):
            self.epoques.append((time.time(), ms))
        if self.ephemerides:
            for e in self.eph.values():
                self.envoyer(e)


class Cas:
    def __init__(self, o, nom):
        self.o, self.nom, self.ecarts, self.procs = o, nom, [], []
        self.d = tempfile.mkdtemp(prefix=f'arret-{nom}-')
        self.api, self.s = port(), None
        self.faux = os.path.join(self.d, 'faux')
        os.mkdir(self.faux)
        with open(os.path.join(self.d, 'rclone'), 'w', encoding='utf-8') as f:
            f.write(RCLONE)
        os.chmod(f.name, 0o755)

    # Mise en place.
    def lancer(self, cmd, **k):
        self.procs.append(subprocess.Popen(cmd, stdout=subprocess.DEVNULL, **k))
        return self.procs[-1]

    def recepteur(self, heure_dans=None, **k):
        """Faux récepteur et relais. `heure_dans` : l'heure en cours commence dans ce nombre de secondes."""
        p = port()
        self.lancer([os.path.abspath(self.o.faux_recepteur), 'rtcm', '11', str(p)], stderr=subprocess.DEVNULL)
        ms = int(time.time() * 1000)
        if heure_dans is None:  # loin d'un changement d'heure : au milieu d'une heure
            vise = ms // 3600000 * 3600000 + 1800000
        else:
            vise = ms // 3600000 * 3600000 - heure_dans * 1000
        for _ in range(50):
            try:
                self.r = Relais(p, round((vise - ms) / 1000) * 1000, **k)
                socket.create_connection((HOTE, p), 1).close()
                break
            except OSError:
                time.sleep(0.1)
        self.r.start()

    def reglages(self, depot):
        self.toml = os.path.join(self.d, 'station.toml')
        with open(self.toml, 'w', encoding='utf-8') as f:
            f.write(f'[station]\nname = "essai"\n[api]\nlisten = "{HOTE}:{self.api}"\n[[pipeline]]\nid = "base"\n'
                    f'[pipeline.station]\nstation_id = 7\n[[pipeline.input]]\nkind = "tcp"\naddress = "{HOTE}:{self.r.port}"\n'
                    '[[pipeline.output]]\nkind = "rinex"\ndir = "rinex"\nversion = "3.04"\nperiod = "hourly"\n'
                    'interval_s = 1\nkeep_days = 7\ngzip = true\nhatanaka = false\n' + ('push = "depot:base"\n' if depot else ''))
        os.chmod(self.toml, 0o600)

    def station(self, heure='synchro'):
        with open(os.path.join(self.d, 'journal'), 'ab') as j:
            self.s = self.lancer([os.path.abspath(self.o.station), '--config', self.toml], cwd=self.d, stderr=j,
                                 env=dict(os.environ, ST_HORLOGE_ETAT=heure, FAUX=self.faux,
                                          STATION_RCLONE=os.path.join(self.d, 'rclone')))
        self.attendre('la Station répond', lambda: self.lire('/api/status'))

    def coupure(self):
        self.s.kill()
        self.s.wait(10)

    # Lecture.
    def verifier(self, cond, quoi):
        print(f'{"ok    " if cond else "ÉCART "}{self.nom} : {quoi}', flush=True)
        if not cond:
            self.ecarts.append(quoi)

    def attendre(self, quoi, condition, delai=40):
        fin = time.monotonic() + delai
        while time.monotonic() < fin:
            v = condition()
            if v:
                return v
            time.sleep(0.1)
        self.verifier(False, f'{quoi}, pas vu en {delai} s ; {self.fichiers("rinex/*/.*") + self.fichiers("rinex/*/*")}')
        raise SystemExit(1)

    def lire(self, route):
        try:
            with urllib.request.urlopen(f'http://{HOTE}:{self.api}{route}', timeout=5) as r:
                return json.load(r)
        except OSError:
            return None

    def sortie(self):
        return self.lire('/api/status')['pipelines'][0]['outputs'][0]

    def regler(self, oui):
        r = urllib.request.Request(f'http://{HOTE}:{self.api}/api/settings/apply', json.dumps({'change': {
            'op': 'output_enable', 'pipeline': 'base', 'index': 0, 'enabled': oui}}).encode(),
            {'Content-Type': 'application/json'})
        t = time.time()
        with urllib.request.urlopen(r, timeout=10) as x:
            self.verifier(x.status == 200, ('reprise' if oui else 'arrêt') + ' sans redémarrage')
        return t

    def fichiers(self, motif):
        return sorted(os.path.relpath(f, self.d) for f in glob.glob(os.path.join(self.d, motif)))

    def tampons(self, mini=0):
        return [f for f in self.fichiers('rinex/*/.spool-*.rtcm') if os.path.getsize(os.path.join(self.d, f)) >= mini]

    def publies(self):
        return self.fichiers('rinex/*/*_MO.rnx.gz')

    def heures(self, fichiers=None):
        """Heures dans la semaine (ms) des époques des fichiers RINEX."""
        vues = []
        for f in self.publies() if fichiers is None else fichiers:
            with gzip.open(os.path.join(self.d, f), 'rt', encoding='ascii') as x:
                for m in re.finditer(r'^> (\d{4} \d\d \d\d \d\d \d\d [ \d]\d)\.', x.read(), re.M):
                    t = datetime.datetime.strptime(m.group(1), '%Y %m %d %H %M %S').replace(tzinfo=datetime.timezone.utc)
                    vues.append(int(t.timestamp() - 315964800) % 604800 * 1000)
        return vues

    def complet(self, parties, quoi, fichiers=None):
        """Toutes les époques transmises pendant les `parties` (début, fin), la dernière exceptée, et aucune en double."""
        ici, attendues = self.heures(fichiers), []
        for a, b in parties:
            attendues += [ms for t, ms in self.r.epoques if a <= t < b][:-1]
        absentes = [x for x in attendues if x not in ici]
        self.verifier(len(attendues) >= 5 and not absentes and len(set(ici)) == len(ici),
                      f'{quoi} : {len(ici)} époques, {len(absentes)} absente(s) sur {len(attendues)}'
                      + (f' : {absentes[:5]}' if absentes else ''))

    def ferme(self, t, delai=15):
        """Attend l'état « arrêté » après l'arrêt demandé à `t` : à cet instant le fichier en cours doit être complet."""
        def fini():
            s = self.sortie()
            if s['state'] == 'disabled':
                return True
            self.stopping.add(s.get('stopping'))
            return False
        self.stopping = set()
        self.attendre('enregistrement arrêté', fini, delai)
        return t

    def muet(self, oui):
        p = os.path.join(self.faux, 'muet')
        if oui:
            with open(p, 'w', encoding='ascii'):
                pass
        else:
            os.unlink(p)

    def appels(self):
        try:
            with open(os.path.join(self.faux, 'appels'), encoding='utf-8') as f:
                return f.read().splitlines()
        except FileNotFoundError:
            return []

    def tout_envoye(self):
        """Le dépôt répond de nouveau : tous les fichiers publiés y arrivent, identiques, et aucun tampon ne reste."""
        self.attendre('envois finis', lambda: not self.tampons())
        def lu(f):
            with open(f, 'rb') as x:
                return x.read()
        ici = {os.path.basename(f): lu(os.path.join(self.d, f)) for f in self.publies()}
        la = {os.path.basename(f): lu(f) for f in glob.glob(os.path.join(self.faux, 'depot', 'base', '*', '*_MO.rnx.gz'))}
        self.verifier(ici and ici == la, f'dépôt : les {len(ici)} fichiers y sont, identiques')

    def debut(self):
        return self.r.epoques[1][0]

    def changement_d_heure(self):
        """Dépôt muet, une heure se ferme et son envoi commence ; la suivante est en cours."""
        self.recepteur(heure_dans=14)
        self.reglages(True)
        self.muet(True)
        self.station()
        self.attendre('envoi de l\'heure fermée, tenu par le dépôt', self.appels)
        self.attendre('heure suivante en cours', lambda: len(self.tampons()) == 2 and
                      9000 < (self.r.epoques[-1][1] - 18000) % 3600000 < 1800000)  # heure GPS : 18 s d'avance
        self.verifier(len(self.tampons()) == 2, 'heure fermée gardée en tampon, heure suivante en cours')

    # Les cas.
    def cas_recepteur_muet(self):
        self.recepteur()
        self.reglages(False)
        self.station()
        self.attendre('enregistrement commencé', lambda: self.tampons() and len(self.r.epoques) > 12)
        self.r.muet = True
        fin = time.time()
        time.sleep(1.5)
        self.coupure()
        self.verifier(len(self.tampons()) == 1 and not self.publies(), 'coupure : tampon laissé')
        self.station()
        time.sleep(3)
        self.ferme(self.regler(False))
        self.verifier(len(self.publies()) == 1 and not self.tampons(), 'fichier de l\'heure en cours publié')
        self.complet([(self.debut(), fin)], 'fichier complet')

    def cas_depot_heure(self):
        self.changement_d_heure()
        t = self.ferme(self.regler(False))
        x = {f: len(self.heures([f])) for f in self.publies()}
        self.verifier(len(x) == 2, f'les deux heures sont publiées sur place, dépôt toujours muet ({x})')
        self.complet([(self.debut(), t)], 'fichiers complets jusqu\'à l\'arrêt')
        self.verifier(len(self.tampons()) == 2, 'les deux heures attendent leur envoi')
        self.muet(False)
        self.tout_envoye()
        self.complet([(self.debut(), t)], 'fichiers toujours complets après l\'envoi')

    def cas_depot_demarrage(self):
        """Une heure en attente d'envoi au démarrage, dépôt muet : les mesures reçues vont quand même sur le disque."""
        self.changement_d_heure()
        fin1 = time.time()
        self.coupure()
        n = len(self.appels())
        self.station()
        deb2 = time.time() + 2
        self.attendre('reprise de l\'envoi, toujours tenu', lambda: len(self.appels()) > n)
        time.sleep(9)
        t = self.regler(False)
        self.ferme(t)
        self.complet([(self.debut(), fin1 - 1), (deb2, t)], 'arrêt : heures complètes sur place')
        self.regler(True)
        deb3 = time.time() + 2
        time.sleep(36)  # au-delà de 30 s, un envoi tenu n'est plus attendu pour écrire
        fin3 = time.time()
        self.coupure()
        self.muet(False)
        self.station()
        self.ferme(self.regler(False))
        self.tout_envoye()
        self.complet([(self.debut(), fin1 - 1), (deb2, t), (deb3, fin3 - 1)], 'reprise puis coupure : rien n\'est perdu')

    def cas_depot_reprise(self):
        """Arrêt puis reprise aussitôt, deux fois : aucune mesure ne manque."""
        self.changement_d_heure()
        self.regler(False)
        self.regler(True)
        time.sleep(3)
        t = self.regler(False)
        self.ferme(t)
        t2 = self.regler(True)
        self.attendre('enregistrement reparti', lambda: self.sortie()['state'] == 'writing' and time.time() > t2 + 8)
        self.muet(False)
        t3 = self.ferme(self.regler(False))
        self.tout_envoye()
        # Chaque geste peut couper l'époque en cours.
        ici = set(self.heures())
        absentes = [ms for a, ms in self.r.epoques if self.debut() <= a < t3 - 1 and ms not in ici and
                    not any(g - 1.5 < a < g + 1.5 for g in (t, t2))]
        self.verifier(len(absentes) <= 2, f'gestes rapprochés : {len(absentes)} époque(s) coupée(s), aucune autre perte')

    def cas_place(self):
        """Arrêt quand le disque n'a plus que sa réserve : dit, mesures gardées, puis publiées quand la place revient."""
        rinex, gros = os.path.join(self.d, 'rinex'), os.path.join(self.d, 'rinex', 'autre')
        os.mkdir(rinex)
        subprocess.run(['mount', '-t', 'tmpfs', '-o', 'size=40m', 'tmpfs', rinex], check=True)
        try:
            self.recepteur()
            self.reglages(False)
            self.station()
            self.attendre('enregistrement commencé', lambda: self.tampons(4000) and len(self.r.epoques) > 12)
            fs = os.statvfs(rinex)
            with open(gros, 'wb') as f:
                f.write(b'x' * (fs.f_bavail * fs.f_frsize - 500000))
            t = self.regler(False)
            self.attendre('manque de place dit', lambda: self.sortie().get('stopping') == 'space')
            self.verifier(self.sortie()['state'] != 'disabled' and self.tampons() and not self.publies(),
                          'arrêt sans place : pas dit fermé, mesures gardées')
            os.unlink(gros)
            self.ferme(t, 30)
            self.complet([(self.debut(), t)], 'place revenue : fichier publié, complet')
        finally:
            self.finir_station()
            subprocess.run(['umount', '-l', rinex], check=False)

    def cas_place_reprise(self):
        """Arrêt de plus d'un passage de la place, puis reprise : les mesures repartent aussitôt."""
        self.recepteur()
        self.reglages(False)
        self.station()
        self.attendre('enregistrement commencé', lambda: self.tampons() and len(self.r.epoques) > 8)
        t = self.ferme(self.regler(False))
        time.sleep(12)
        t2 = self.regler(True)
        self.attendre('mesures suivantes', lambda: time.time() > t2 + 8)
        t3 = self.ferme(self.regler(False))
        self.complet([(self.debut(), t), (t2 + 0.5, t3)], 'reprise après un long arrêt : complet')

    def cas_reprise_pendant_calcul(self):
        """Reprise alors que l'arrêt calcule encore un gros fichier en attente : les mesures reçues sont pour la suite."""
        self.recepteur()
        self.reglages(False)
        self.station()
        self.attendre('enregistrement commencé', lambda: self.tampons(4000) and len(self.r.epoques) > 12)
        t = self.regler(False)
        self.ferme(t)
        self.regler(True)
        self.attendre('suite commencée', lambda: self.tampons(4000))
        with open(os.path.join(self.d, self.tampons()[0]), 'rb') as f:
            mesures = f.read()
        ancien = int(time.time()) // 3600 * 3600 - 86400 * 2
        jour = os.path.join(self.d, 'rinex', time.strftime('%Y%m%d', time.gmtime(ancien)))
        os.mkdir(jour)
        with open(os.path.join(jour, f'.spool-{ancien}.rtcm'), 'wb') as f:
            f.write(mesures * (150000000 // len(mesures)))
        self.regler(False)
        time.sleep(0.3)
        t = self.regler(True)
        self.attendre('suite reprise', lambda: self.r.epoques[-1][0] > t + 12)
        t2 = self.ferme(self.regler(False), 120)
        self.complet([(t + 0.5, t2)], 'reprise pendant un calcul : aucune mesure perdue', [
            f for f in self.publies() if jour not in os.path.join(self.d, f)])

    def cas_depot_sigterm(self):
        self.changement_d_heure()
        t = self.regler(False)
        self.s.send_signal(signal.SIGTERM)
        self.verifier(self.s.wait(15) == 0, 'la Station s\'éteint sans attendre le dépôt')
        self.station()
        self.ferme(t)
        self.complet([(self.debut(), t)], 'fichiers complets sur place, dépôt toujours muet')
        self.muet(False)
        self.tout_envoye()

    def cas_depot_coupure(self):
        self.changement_d_heure()
        t = self.regler(False)
        self.coupure()
        self.station()
        self.ferme(t)
        self.complet([(self.debut(), t)], 'fichiers complets sur place, dépôt toujours muet')
        self.verifier(self.sortie()['state'] == 'disabled', 'toujours arrêté')
        self.muet(False)
        self.tout_envoye()

    def heure_pas_sure(self):
        self.recepteur()
        self.reglages(False)
        self.station('non')
        self.attendre('mesures en attente', lambda: self.fichiers('rinex/.attente-*') and len(self.r.epoques) > 12)
        t = self.regler(False)
        time.sleep(3)
        s = self.sortie()
        self.verifier(s['state'] != 'disabled' and s.get('stopping') == 'clock' and not self.publies(),
                      f'arrêt : les mesures attendent l\'heure, et l\'état le dit ({s["state"]}, {s.get("stopping")})')
        return t

    def cas_heure_revenue(self):
        t = self.heure_pas_sure()
        self.r.ephemerides = True
        self.ferme(t)
        self.complet([(self.debut(), t)], 'heure devenue sûre : fichier publié, complet jusqu\'à l\'arrêt')
        self.verifier(max(self.heures()) <= max(ms for a, ms in self.r.epoques if a < t + 1), 'rien d\'enregistré après l\'arrêt')
        self.verifier(not self.fichiers('rinex/.attente-*') and not self.tampons(), 'plus rien en attente')

    def cas_heure_relance(self):
        t = self.heure_pas_sure()
        self.s.send_signal(signal.SIGTERM)
        self.verifier(self.s.wait(15) == 0, 'la Station s\'éteint sans attendre l\'heure')
        self.station()
        self.ferme(t)
        self.complet([(self.debut(), t)], 'relancée avec une heure sûre : fichier publié, complet')

    def cas_heure_reprise(self):
        t = self.heure_pas_sure()
        t2 = self.regler(True)
        self.attendre('mesures suivantes', lambda: time.time() > t2 + 8)
        t3 = self.regler(False)
        self.r.ephemerides = True
        self.ferme(t3)
        self.complet([(self.debut(), t), (t2 + 1, t3)], 'arrêt, reprise puis arrêt avant l\'heure sûre : tout est publié')

    def finir_station(self):
        if self.s and self.s.poll() is None:
            self.s.terminate()
            self.s.wait(15)

    def finir(self):
        for p in self.procs:
            if p.poll() is None:
                p.terminate()
        for p in self.procs:
            try:
                p.wait(15)
            except subprocess.TimeoutExpired:
                p.kill()
        if self.ecarts:
            with open(os.path.join(self.d, 'journal'), encoding='utf-8', errors='replace') as f:
                print(''.join(f.readlines()[-40:]))
        shutil.rmtree(self.d, ignore_errors=True)


def jouer(o, nom):
    c = Cas(o, nom)
    try:
        getattr(c, 'cas_' + nom)()
    except SystemExit:
        pass
    except Exception as e:  # pylint: disable=broad-except
        c.verifier(False, f'{type(e).__name__} : {e} (ligne {e.__traceback__.tb_next.tb_lineno})')
    finally:
        c.finir()
    return len(c.ecarts)


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--station', required=True)
    a.add_argument('--faux-recepteur', required=True)
    a.add_argument('--cas')
    o = a.parse_args()
    if o.cas:
        return 1 if jouer(o, o.cas) else 0
    noms = [n[4:] for n in dir(Cas) if n.startswith('cas_')]
    fils = [subprocess.Popen([sys.executable, '-I', os.path.abspath(__file__), '--station', o.station,
                              '--faux-recepteur', o.faux_recepteur, '--cas', n], stdout=subprocess.PIPE) for n in noms]
    rouges = 0
    for n, f in zip(noms, fils):
        sys.stdout.write(f.communicate()[0].decode('utf-8', 'replace'))
        rouges += f.returncode != 0
    print(f'arrêt dans les cas difficiles : {len(noms)} cas, {rouges} en écart')
    return 1 if rouges else 0


if __name__ == '__main__':
    sys.exit(main())

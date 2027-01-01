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
import random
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


PORTS_RENDUS = set()


def port():
    """Port d'écoute libre, hors de la plage où le noyau prend les siens : une connexion ou un faux
    serveur de l'essai ne peut pas l'occuper avant la Station. Tiré au hasard : les cas tournent ensemble."""
    while True:
        p = random.randrange(22000, 32000)
        with socket.socket() as s:
            try:
                s.bind((HOTE, p))
            except OSError:
                continue
        if p not in PORTS_RENDUS:
            PORTS_RENDUS.add(p)
            return p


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
        self.remplir = 0  # éphémérides répétées à chaque époque, pour un flux chargé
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
            if self.remplir and self.eph:
                e = next(iter(self.eph.values()))
                self.envoyer(e * self.remplir)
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
        delai *= self.o.lent if delai <= 40 else 1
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

    def complet(self, parties, quoi, fichiers=None, mini=5):
        """Toutes les époques transmises pendant les `parties` (début, fin), la dernière exceptée, et aucune en double."""
        ici, attendues = self.heures(fichiers), []
        for a, b in parties:
            attendues += [ms for t, ms in self.r.epoques if a <= t < b][:-1]
        absentes = [x for x in attendues if x not in ici]
        self.verifier(len(attendues) >= mini and not absentes and len(set(ici)) == len(ici),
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
        """Disque plein à l'arrêt : dit, mesures gardées, puis publiées quand la place revient, même après une relance."""
        rinex, gros = os.path.join(self.d, 'rinex'), os.path.join(self.d, 'rinex', 'autre')
        os.mkdir(rinex)
        subprocess.run(['mount', '-t', 'tmpfs', '-o', 'size=40m', 'tmpfs', rinex], check=True)

        def remplir():
            f = os.open(gros, os.O_WRONLY | os.O_CREAT, 0o644)
            try:
                while os.write(f, b'x' * 65536):
                    pass
            except OSError:
                os.close(f)

        def retenu(quoi):
            self.attendre('manque de place dit', lambda: self.sortie().get('stopping') == 'space')
            time.sleep(12)
            self.verifier(self.sortie()['state'] != 'disabled' and self.sortie().get('stopping') == 'space' and
                          self.tampons() and not self.publies(), quoi + ' : pas dit fermé, mesures gardées')
        try:
            self.recepteur()
            self.reglages(False)
            self.station()
            self.attendre('enregistrement commencé', lambda: self.tampons(4000) and len(self.r.epoques) > 12)
            fin = time.time()
            remplir()
            t = self.regler(False)
            retenu('arrêt disque plein')
            self.s.send_signal(signal.SIGTERM)
            self.verifier(self.s.wait(15) == 0, 'la Station s\'éteint sans attendre la place')
            self.station()
            retenu('relancée, disque toujours plein')
            os.unlink(gros)
            self.ferme(t, 30)
            self.complet([(self.debut(), fin)], 'place revenue : fichier publié, complet')
        finally:
            if self.s and self.s.poll() is None:
                self.s.terminate()
                self.s.wait(15)
            subprocess.run(['umount', '-l', rinex], check=False)

    def cas_lecture_seule(self):
        """Disque passé en lecture seule, puis disque parti : l'état ne dit jamais le fichier publié."""
        rinex, garde = os.path.join(self.d, 'rinex'), os.path.join(self.d, 'garde')

        def mount(*a):
            subprocess.run(a, check=True)

        def retenu(motif):
            self.attendre(f'« {motif} » dit', lambda: self.sortie().get('stopping') == motif)
            time.sleep(4)
            self.verifier(self.sortie()['state'] != 'disabled' and self.sortie().get('stopping') == motif and
                          not self.publies(), f'« {motif} » : pas dit arrêté, fichier pas publié')

        def reessayer():
            r = urllib.request.Request(f'http://{HOTE}:{self.api}/api/records/push/retry', b'{}', {'Content-Type': 'application/json'})
            with urllib.request.urlopen(r, timeout=10) as x:
                self.verifier(json.load(x)['retried'] == 1, 'nouvel essai demandé')
        os.mkdir(rinex)
        os.mkdir(garde)
        mount('mount', '-t', 'tmpfs', '-o', 'size=40m', 'tmpfs', garde)
        mount('mount', '--bind', garde, rinex)
        try:
            self.recepteur()
            self.reglages(True)
            self.station()
            self.attendre('enregistrement commencé', lambda: self.tampons(4000) and len(self.r.epoques) > 12)
            mount('mount', '--bind', garde, rinex)
            mount('mount', '-o', 'remount,bind,ro', rinex)
            t = self.regler(False)
            retenu('error')
            self.verifier(len(self.tampons()) == 1, 'lecture seule : mesures gardées')
            mount('umount', '-l', rinex)
            reessayer()
            self.ferme(t, 30)
            self.complet([(self.debut(), t)], 'écriture revenue : fichier publié, complet')
        finally:
            if self.s and self.s.poll() is None:
                self.s.terminate()
                self.s.wait(15)
            for x in (rinex, garde):
                subprocess.run(['umount', '-l', x], check=False)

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

    def cas_reprise_place_lente(self):
        """Sortie arrêtée au démarrage avec un gros tampon, reprise pendant sa publication."""
        self.recepteur()
        self.reglages(False)
        self.station()
        self.attendre('enregistrement commencé', lambda: self.tampons(4000) and len(self.r.epoques) > 12)
        self.coupure()
        with open(self.toml, encoding='utf-8') as f:
            t = f.read()
        with open(self.toml, 'w', encoding='utf-8') as f:
            f.write(t.replace('kind = "rinex"', 'kind = "rinex"\nenabled = false').replace('"hourly"', '"daily"'))
        with open(os.path.join(self.d, self.tampons()[0]), 'rb') as f:
            mesures = f.read()
        jour, _ = self.gros_jour(mesures)
        self.station()
        time.sleep(1)
        t = self.regler(True)
        self.attendre('gros fichier publié', lambda: [f for f in self.publies() if jour in f], 60)
        # La publication peut être très courte : compter depuis la reprise, pour laisser passer assez d'époques.
        self.attendre('mesures suivantes', lambda: len([1 for x, _ in self.r.epoques if x > t + 1.5]) > 7, 60)
        t2 = self.ferme(self.regler(False), 60)
        self.complet([(t + 1.5, t2)], 'reprise pendant la fermeture, au démarrage', [f for f in self.publies() if jour not in f])

    def gros_jour(self, mesures):
        """Tampon d'un jour entier d'avant-hier (--taille époques, une par seconde), fait des trames 1077 de `mesures`
        remises à l'heure de ce jour."""
        trames, k = [], 0
        while k + 6 <= len(mesures):
            n = ((mesures[k + 1] & 3) << 8) + mesures[k + 2] + 6
            f = mesures[k:k + n]
            if len(f) == n and (f[3] << 4) + (f[4] >> 4) == 1077:
                trames.append(f)
            k += n
        debut = int(time.time()) // 86400 * 86400 - 2 * 86400
        jour = time.strftime('%Y%m%d', time.gmtime(debut))
        tow = (debut + 18 - 315964800) % 604800 * 1000
        # Le contrôle est linéaire : l'effet de chaque bit de l'heure est calculé une fois par longueur de trame.
        effets = {}
        os.makedirs(os.path.join(self.d, 'rinex', jour))
        with open(os.path.join(self.d, 'rinex', jour, f'.spool-{debut}.rtcm'), 'wb') as sortie:
            for e in range(self.o.taille):
                f = trames[e % len(trames)]
                if len(f) not in effets:
                    effets[len(f)] = [crc24q((1 << (10 + b)).to_bytes(5, 'big') + bytes(len(f) - 14)) for b in range(30)]
                mot = int.from_bytes(f[6:11], 'big')
                neuf = ((tow + e * 1000) % SEMAINE) << 10 | (mot & 0x3FF)
                crc = int.from_bytes(f[-3:], 'big')
                for b in range(30):
                    if (mot ^ neuf) >> (10 + b) & 1:
                        crc ^= effets[len(f)][b]
                sortie.write(f[:6] + neuf.to_bytes(5, 'big') + f[11:-3] + crc.to_bytes(3, 'big'))
        return jour, tow

    def reprise_pendant_calcul(self):
        """Arrêt, puis reprise alors que le calcul d'un gros fichier en attente commence. Rend l'heure de la reprise."""
        self.recepteur()
        self.reglages(False)
        with open(self.toml, encoding='utf-8') as f:
            t = f.read().replace('"hourly"', '"daily"')
        with open(self.toml, 'w', encoding='utf-8') as f:
            f.write(t)
        self.station()
        self.attendre('enregistrement commencé', lambda: self.tampons(4000) and len(self.r.epoques) > 12)
        with open(os.path.join(self.d, self.tampons()[0]), 'rb') as f:
            mesures = f.read()
        self.jour, self.tow = self.gros_jour(mesures)
        # Plus que la file de diffusion en deux secondes ; pendant huit secondes, pour que la file de l'enregistrement suffise
        # même si une machine lente met une minute à calculer.
        self.r.remplir = 1500
        fin = threading.Timer(8, setattr, (self.r, 'remplir', 0))
        fin.daemon = True
        fin.start()
        self.regler(False)
        time.sleep(0.4)
        return self.regler(True)

    def gros_complet(self):
        gros = [f for f in self.publies() if self.jour in f]
        ici = self.heures(gros)
        self.verifier(len(gros) == 1 and ici == [(self.tow + e * 1000) % SEMAINE for e in range(self.o.taille)],
                      f'gros fichier publié et complet : {len(ici)} époques')

    def cas_reprise_pendant_calcul(self):
        """Les mesures reçues pendant ce calcul sont pour la suite, même au-delà de la file de diffusion."""
        t = self.reprise_pendant_calcul()
        self.attendre('gros fichier publié', lambda: [f for f in self.publies() if self.jour in f], self.o.lent * 60)
        duree = time.time() - t
        self.r.remplir = 0
        time.sleep(6)
        t2 = self.ferme(self.regler(False), self.o.lent * 60)
        print(f'calcul du gros fichier après la reprise : {duree:.1f} s')
        self.gros_complet()
        self.verifier(self.sortie()['lagged_frames'] == 0, f'aucune trame perdue ({self.sortie()["lagged_frames"]})')
        self.complet([(t + 0.5, t2)], 'reprise pendant un calcul : aucune mesure perdue', [
            f for f in self.publies() if self.jour not in f])

    def cas_reprise_calcul_sigterm(self):
        """La Station s'éteint pendant ce calcul : ce que la reprise a reçu est gardé."""
        t = self.reprise_pendant_calcul()
        time.sleep(2.6)
        fin = time.time()
        self.s.send_signal(signal.SIGTERM)
        self.verifier(self.s.wait(self.o.lent * 60) == 0, 'la Station s\'éteint')
        self.station()
        self.ferme(self.regler(False), self.o.lent * 60)
        self.gros_complet()
        self.complet([(t + 0.2, fin)], 'éteinte pendant un calcul : mesures de la reprise gardées', [
            f for f in self.publies() if self.jour not in f], 1)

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
    a.add_argument('--taille', type=int, default=86400, help='époques du gros fichier')
    a.add_argument('--lent', type=int, default=1, help='délais multipliés (valgrind)')
    o = a.parse_args()
    if o.cas:
        return 1 if jouer(o, o.cas) else 0
    noms = [n[4:] for n in dir(Cas) if n.startswith('cas_')]
    fils = [subprocess.Popen([sys.executable, '-I', os.path.abspath(__file__), '--station', o.station,
                              '--faux-recepteur', o.faux_recepteur, '--cas', n,
                              '--taille', str(o.taille), '--lent', str(o.lent)], stdout=subprocess.PIPE) for n in noms]
    rouges = 0
    for n, f in zip(noms, fils):
        sys.stdout.write(f.communicate()[0].decode('utf-8', 'replace'))
        rouges += f.returncode != 0
    print(f'arrêt dans les cas difficiles : {len(noms)} cas, {rouges} en écart')
    return 1 if rouges else 0


if __name__ == '__main__':
    sys.exit(main())

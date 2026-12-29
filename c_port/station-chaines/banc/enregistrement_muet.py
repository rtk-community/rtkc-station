#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Disque des enregistrements qui ne répond plus, avec la vraie Station C.

    python3 -I enregistrement_muet.py --station <rtkc-station> --faux-recepteur <faux_recepteur> --muet <disque_muet.so>
        [--cas NOM]

Tout tourne sur 127.0.0.1, avec un faux rclone. disque_muet.so fait attendre, sans erreur, chaque accès au disque
choisi. Deux enregistrements (RINEX et brut) sont sur ce disque, un troisième sur un autre, et un client lit la
diffusion sans arrêt. Chaque cas bloque le disque à un moment différent et vérifie : diffusion sans trou de plus de
2 s, page qui répond, l'autre enregistrement continue, le blocage est dit, et rien n'est perdu au retour du disque
tant que la mémoire prévue suffit.

Un vrai blocage dans le noyau peut en plus empêcher le programme de se terminer : cela n'est pas joué ici.
Code de sortie : 0 si tout est conforme, 1 sinon. Durée : trois minutes environ."""
import argparse
import fcntl
import importlib.util
import json
import os
import signal
import socket
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request

sys.dont_write_bytecode = True  # aucun fichier laissé à côté du banc
ICI = os.path.dirname(os.path.abspath(__file__))
_s = importlib.util.spec_from_file_location('arret_cas', os.path.join(ICI, 'arret_cas.py'))
arret_cas = importlib.util.module_from_spec(_s)
_s.loader.exec_module(arret_cas)
HOTE = arret_cas.HOTE
BLOCAGE = 30


class Client(threading.Thread):
    """Client de la diffusion : instant et heure de chaque époque GPS reçue."""

    def __init__(self, p):
        super().__init__(daemon=True)
        self.p, self.recues, self.coupures = p, [], 0
        self.start()

    def run(self):
        while True:
            try:
                with socket.create_connection((HOTE, self.p), 5) as s:
                    self.lire(s)
            except OSError:
                pass
            self.coupures += 1
            time.sleep(0.2)

    def lire(self, s):
        b = b''
        s.settimeout(None)
        while d := s.recv(262144):
            b += d
            k = 0
            while len(b) - k >= 6:
                n = ((b[k + 1] & 3) << 8) + b[k + 2] + 6
                if len(b) - k < n:
                    break
                if (b[k + 3] << 4) + (b[k + 4] >> 4) == 1077:
                    self.recues.append((time.time(), int.from_bytes(b[k + 6:k + 10], 'big') >> 2))
                k += n
            b = b[k:]


class Page(threading.Thread):
    """La page : /api/status demandé sans arrêt, durée de chaque réponse."""

    def __init__(self, api):
        super().__init__(daemon=True)
        self.api, self.durees, self.finir = api, [], False
        self.start()

    def run(self):
        while not self.finir:
            t = time.time()
            try:
                with urllib.request.urlopen(f'http://{HOTE}:{self.api}/api/status', timeout=60) as r:
                    r.read()
            except OSError:
                pass
            self.durees.append((t, time.time() - t))
            time.sleep(0.25)


class Muet(arret_cas.Cas):
    def __init__(self, o, nom):
        super().__init__(o, nom)
        self.liste, self.trace = os.path.join(self.d, 'muets'), os.path.join(self.d, 'trace')
        self.ici = [os.path.join(self.d, x) for x in ('rinex', 'brut')]
        self.blocages = []
        for x in ('rinex', 'autre'):
            os.mkdir(os.path.join(self.d, x))
            subprocess.run(['mount', '-t', 'tmpfs', '-o', 'size=400m', 'tmpfs', os.path.join(self.d, x)], check=True)
        os.mkdir(os.path.join(self.d, 'brut'))

    def preparer(self, depot=False, **k):
        self.recepteur(**k)
        self.reglages(depot)
        self.pt = arret_cas.port()
        with open(self.toml, 'a', encoding='utf-8') as f:
            f.write(f'[[pipeline.output]]\nkind = "tcp_server"\nlisten = "{HOTE}:{self.pt}"\n'
                    '[[pipeline.output]]\nkind = "file"\ndir = "brut"\nkeep_days = 7\n'
                    '[[pipeline.output]]\nkind = "file"\ndir = "autre"\nkeep_days = 7\n')

    def station(self, heure='synchro'):
        avant = dict(os.environ)
        # Programme construit avec ASan : sa bibliothèque d'abord.
        asan = [x.split()[2] for x in subprocess.run(['ldd', self.o.station], capture_output=True, text=True, check=True)
                .stdout.splitlines() if 'libasan' in x]
        os.environ.update(LD_PRELOAD=':'.join(asan + [os.path.abspath(self.o.muet)]), DISQUE_MUET=self.liste, DISQUE_PRINCIPAL=self.trace,
                          DISQUE_DOSSIERS=':'.join(self.ici))
        try:
            super().station(heure)
        finally:
            os.environ.clear()
            os.environ.update(avant)
        self.client, self.page = Client(self.pt), Page(self.api)

    def commencer(self, mini=10, **k):
        self.preparer(**k)
        self.station()
        self.attendre('enregistrement commencé', lambda: self.tampons() and len(self.r.epoques) > mini)

    def bloquer(self):
        self.verrou = open(self.liste + '-', 'w', encoding='utf-8')  # pylint: disable=consider-using-with
        self.verrou.write('\n'.join(self.ici))
        self.verrou.flush()
        fcntl.flock(self.verrou, fcntl.LOCK_EX)
        os.rename(self.liste + '-', self.liste)
        self.blocages.append([time.time(), None])

    def debloquer(self):
        os.unlink(self.liste)
        self.verrou.close()
        self.blocages[-1][1] = time.time()

    def sortir(self, k):
        return self.lire('/api/status')['pipelines'][0]['outputs'][k]

    def brut(self, dossier):
        """Heures (ms) des époques d'un enregistrement brut."""
        vues = []
        for f in self.fichiers(dossier + '/*/*.rtcm3'):
            with open(os.path.join(self.d, f), 'rb') as x:
                b = x.read()
            k = 0
            while len(b) - k >= 6:
                n = ((b[k + 1] & 3) << 8) + b[k + 2] + 6
                if b[k] != 0xD3 or arret_cas.crc24q(b[k:k + n]):
                    self.verifier(False, f'{f} : trame abîmée à {k}')
                    break
                if (b[k + 3] << 4) + (b[k + 4] >> 4) == 1077:
                    vues.append(int.from_bytes(b[k + 6:k + 10], 'big') >> 2)
                k += n
        return vues

    def entier(self, dossier, parties, quoi):
        ici = self.brut(dossier)
        attendues = [ms for a, b in parties for ms in [x for t, x in self.r.epoques if a <= t < b][:-1]]
        absentes = [x for x in attendues if x not in ici]
        self.verifier(len(attendues) >= 5 and not absentes and len(set(ici)) == len(ici),
                      f'{quoi} : {len(ici)} époques, {len(absentes)} absente(s) sur {len(attendues)}')

    def dit(self, k=0, delai=20):
        """Le blocage est dit par l'état."""
        self.attendre('blocage dit', lambda: self.sortir(k).get('disk_silent') is True, delai)
        s = self.sortir(k)
        self.verifier(s['state'] == 'error' and 'ne répond plus' in (s['last_error'] or ''),
                      f'blocage dit après {time.time() - self.blocages[-1][0]:.0f} s : {s["last_error"]}')

    def revenu(self, etat='writing'):
        self.attendre('le disque répond de nouveau', lambda: not self.sortir(0).get('disk_silent') and
                      self.sortir(0)['state'] == etat and self.sortir(3)['state'] == 'writing', 20)

    def tranquille(self):
        """Pendant toute la vie de la Station : diffusion et page sans arrêt, aucun accès de la boucle au disque."""
        e = [t for t, _ in self.client.recues]
        self.page.finir = True
        trou = max([b - a for a, b in zip(e, e[1:])] or [999])
        self.verifier(len(e) > 5 and trou <= 2 and not self.client.coupures,
                      f'diffusion : plus long trou {trou:.1f} s, {self.client.coupures} coupure(s)')
        lente = max(d for _, d in self.page.durees)
        self.verifier(lente < 2, f'page : réponse la plus lente {lente:.2f} s')
        try:
            with open(self.trace, encoding='utf-8') as f:
                acces = f.readlines()
        except FileNotFoundError:
            acces = []
        self.verifier(not acces, f'boucle principale : {len(acces)} accès au disque {acces[:2] if acces else ""}')

    def demander(self, route, corps=None):
        """(code, durée, réponse) ; code 0 : connexion fermée."""
        r = urllib.request.Request(f'http://{HOTE}:{self.api}{route}', None if corps is None else json.dumps(corps).encode(),
                                   {'Content-Type': 'application/json'})
        t = time.time()
        try:
            with urllib.request.urlopen(r, timeout=60) as x:
                return x.status, time.time() - t, x.read()
        except urllib.error.HTTPError as e:
            return e.code, time.time() - t, e.read()
        except (OSError, urllib.error.URLError, ValueError) as e:
            return 0, time.time() - t, str(e).encode()

    def eteindre(self, delai=15):
        t = time.time()
        self.page.finir = True
        self.s.send_signal(signal.SIGTERM)
        try:
            code = self.s.wait(60)
        except subprocess.TimeoutExpired:
            code = 'aucune fin'
            self.s.kill()
        self.verifier(code == 0 and time.time() - t < delai, f'SIGTERM : fin en {time.time() - t:.1f} s, code {code}')

    def finir(self):
        if self.blocages and self.blocages[-1][1] is None:
            self.debloquer()
        for x in ('rinex', 'autre'):
            subprocess.run(['umount', '-l', os.path.join(self.d, x)], check=False)
        super().finir()

    # Les cas.
    def cas_marche(self):
        """En pleine écriture, 30 s ; l'autre disque continue."""
        self.commencer()
        self.bloquer()
        self.dit()
        n = len(self.brut('autre'))
        time.sleep(6)
        self.verifier(len(self.brut('autre')) >= n + 4, 'l\'enregistrement sur l\'autre disque continue')
        self.verifier(not self.sortir(3).get('stopping') and not self.sortir(3).get('lagged_frames'), 'aucune trame perdue')
        time.sleep(max(0, self.blocages[0][0] + BLOCAGE - time.time()))
        self.debloquer()
        self.revenu()
        time.sleep(2)
        t = self.regler(False)
        self.ferme(t)
        self.complet([(self.debut(), t)], 'RINEX : tout y est, blocage compris')
        self.entier('brut', [(self.debut(), t)], 'brut : tout y est, blocage compris')
        self.entier('autre', [(self.debut(), t)], 'autre disque : tout y est')
        self.verifier(not self.sortir(0)['lagged_frames'], 'aucune trame perdue')
        self.tranquille()
        self.eteindre()

    def cas_heure(self):
        """Au changement d'heure."""
        self.commencer(heure_dans=14, mini=4)
        self.attendre('fin de l\'heure', lambda: (self.r.epoques[-1][1] - 18000) % 3600000 > 3597000)
        self.bloquer()
        self.dit()
        time.sleep(max(0, self.blocages[0][0] + BLOCAGE - time.time()))
        self.debloquer()
        self.revenu()
        self.attendre('heure fermée publiée', self.publies)
        t = self.regler(False)
        self.ferme(t)
        self.verifier(len(self.publies()) == 2, 'les deux heures sont publiées')
        self.complet([(self.debut(), t)], 'tout y est, changement d\'heure compris')
        self.tranquille()
        self.eteindre()

    def cas_demarrage(self):
        """Dès le démarrage : la place des autres disques se mesure quand même."""
        self.preparer()
        vieux = os.path.join(self.d, 'autre', '20200101')
        os.mkdir(vieux)
        self.bloquer()
        self.station()
        debut = time.time() + 2
        self.dit()
        self.attendre('l\'autre disque enregistre', lambda: len(self.brut('autre')) > 5, 24)
        time.sleep(max(0, self.blocages[0][0] + BLOCAGE - time.time()))
        self.verifier(os.path.isdir(vieux), 'place pas encore connue : aucun jour effacé')
        self.debloquer()
        self.revenu()
        self.attendre('place connue : le vieux jour part', lambda: not os.path.isdir(vieux))
        time.sleep(3)
        t = self.regler(False)
        self.ferme(t)
        self.complet([(debut, t)], 'RINEX : tout depuis le démarrage')
        self.entier('autre', [(debut, t)], 'autre disque : tout depuis le démarrage')
        self.tranquille()
        self.eteindre()

    def cas_arret(self):
        """Arrêt demandé pendant le blocage : jamais dit « arrêté » avant le retour du disque."""
        self.commencer()
        self.bloquer()
        t = self.regler(False)
        self.verifier(time.time() - t < 2, 'demande d\'arrêt : réponse immédiate')
        self.attendre('blocage dit', lambda: self.sortir(0).get('stopping') == 'silent', 20)
        time.sleep(5)
        s = self.sortir(0)
        self.verifier(s['state'] == 'writing' and s['stopping'] == 'silent' and s.get('disk_silent') is True,
                      f'pas dit arrêté pendant le blocage ({s["state"]}, {s.get("stopping")})')
        time.sleep(max(0, self.blocages[0][0] + BLOCAGE - time.time()))
        self.debloquer()
        self.ferme(t)
        self.complet([(self.debut(), t)], 'retour du disque : fichier publié, complet jusqu\'à l\'arrêt')
        self.tranquille()
        self.eteindre()

    def cas_arret_reprise(self):
        """Arrêt, reprise, arrêt, reprise pendant le blocage : faits au retour, dans l'ordre."""
        self.commencer()
        self.bloquer()
        gestes = []
        for oui in (False, True, False, True):
            gestes.append(self.regler(oui))
            time.sleep(6)
        time.sleep(4)
        self.debloquer()
        self.revenu()
        time.sleep(3)
        t = self.regler(False)
        self.ferme(t)
        a, b, c, d = gestes
        self.complet([(self.debut(), a), (b + 0.5, c), (d + 0.5, t)], 'chaque partie enregistrée est complète')
        ici = set(self.heures())
        trop = [ms for x, ms in self.r.epoques if (a + 1.5 < x < b - 1.5 or c + 1.5 < x < d - 1.5) and ms in ici]
        self.verifier(not trop, f'rien n\'est enregistré entre un arrêt et la reprise ({len(trop)})')
        self.tranquille()
        self.eteindre()

    def cas_sigterm(self):
        """La Station s'éteint pendant le blocage ; au démarrage suivant, ce qui était écrit est publié."""
        self.commencer(mini=15)
        self.bloquer()
        fin = self.blocages[0][0]
        self.dit()
        self.tranquille()
        self.eteindre(10)
        self.debloquer()
        self.station()
        time.sleep(4)
        self.ferme(self.regler(False))
        self.complet([(self.debut(), fin - 1)], 'relancée : tout ce qui était écrit avant le blocage')

    def tout_arreter(self):
        for k in (0, 2, 3):
            self.demander('/api/settings/apply', {'change': {'op': 'output_enable', 'pipeline': 'base', 'index': k, 'enabled': False}})
        self.attendre('arrêtés', lambda: all(self.sortir(k)['state'] == 'disabled' for k in (0, 2, 3)))
        time.sleep(12)

    def cas_sigterm_page(self):
        """Extinction pendant qu'une demande de la page est retenue, enregistrements déjà arrêtés."""
        self.commencer()
        self.tout_arreter()
        self.bloquer()
        threading.Thread(target=self.demander, args=('/api/records',), daemon=True).start()
        time.sleep(1)
        self.eteindre(10)

    def cas_sigterm_diagnostic(self):
        """Même chose, avec un diagnostic en cours."""
        self.commencer()
        self.tout_arreter()
        self.bloquer()
        self.verifier(self.demander('/api/diagnostics/run', {})[0] == 202, 'diagnostic demandé pendant le blocage')
        time.sleep(1)
        self.eteindre(10)

    def cas_sauvegarde(self):
        """La sauvegarde programmée part vers un disque qui ne répond plus : elle attend, seule."""
        copies = os.path.join(self.d, 'copies')
        os.mkdir(copies)
        self.preparer()
        with open(self.toml, 'a', encoding='utf-8') as f:
            f.write(f'[backup]\ndir = "{copies}"\nrecipients = ["age1t7rxyev2z3rw82stdlrrepyc39nvn86l5078zqkf5uasdy86jp6svpy7pa"]\nevery_h = 24\n')
        self.ici = [copies]
        os.environ['STATION_BACKUP_DELAY_S'] = '6'
        self.station()
        os.environ.pop('STATION_BACKUP_DELAY_S')
        self.attendre('enregistrement commencé', lambda: self.tampons() and len(self.r.epoques) > 2)
        self.bloquer()
        def etat():
            return json.dumps(self.lire('/api/status')['backup'], ensure_ascii=False)
        self.attendre('blocage dit', lambda: 'ne répond plus' in etat(), 90)
        self.verifier(not os.listdir(copies), 'aucune copie pendant le blocage')
        self.debloquer()
        self.attendre('sauvegarde faite au retour du disque', lambda: [x for x in os.listdir(copies) if x.endswith('.age')], 20)
        self.attendre('réussite dite', lambda: 'ne répond plus' not in etat(), 20)
        self.verifier(not self.sortir(0)['lagged_frames'] and self.sortir(0)['state'] == 'writing', 'enregistrement jamais gêné')
        self.tranquille()
        self.eteindre()

    def cas_sigterm_sauvegarde(self):
        """Extinction pendant que la sauvegarde attend son disque."""
        copies = os.path.join(self.d, 'copies')
        os.mkdir(copies)
        self.preparer()
        with open(self.toml, 'a', encoding='utf-8') as f:
            f.write(f'[backup]\ndir = "{copies}"\nrecipients = ["age1t7rxyev2z3rw82stdlrrepyc39nvn86l5078zqkf5uasdy86jp6svpy7pa"]\nevery_h = 24\n')
        self.ici = [copies]
        self.bloquer()
        os.environ['STATION_BACKUP_DELAY_S'] = '2'
        self.station()
        os.environ.pop('STATION_BACKUP_DELAY_S')
        self.attendre('enregistrement commencé', lambda: self.tampons() and len(self.r.epoques) > 8)
        self.tranquille()
        self.eteindre(10)

    def cas_exclusion(self):
        """Sauvegarde pendant que le disque des enregistrements ne répond plus : faite, sans rien retenir."""
        copies = os.path.join(self.d, 'copies')
        self.preparer()
        with open(self.toml, 'a', encoding='utf-8') as f:
            f.write(f'[backup]\ndir = "{copies}"\nrecipients = ["age1t7rxyev2z3rw82stdlrrepyc39nvn86l5078zqkf5uasdy86jp6svpy7pa"]\n'
                    'every_h = 24\n')
        os.environ['STATION_BACKUP_DELAY_S'] = '8'
        self.station()
        os.environ.pop('STATION_BACKUP_DELAY_S')
        self.attendre('enregistrement commencé', lambda: self.tampons() and len(self.r.epoques) > 2)
        self.bloquer()
        self.attendre('sauvegarde faite', lambda: os.path.isdir(copies) and [x for x in os.listdir(copies) if x.endswith('.age')], 40)
        self.debloquer()
        self.revenu()
        self.tranquille()
        self.eteindre()

    def cas_tuee(self):
        """kill -9 pendant le blocage."""
        self.commencer(mini=15)
        self.bloquer()
        fin = self.blocages[0][0]
        time.sleep(12)
        self.tranquille()
        self.coupure()
        self.debloquer()
        self.station()
        time.sleep(4)
        self.ferme(self.regler(False))
        self.complet([(self.debut(), fin - 1)], 'relancée : tout ce qui était écrit avant le blocage')

    def cas_publication(self):
        """Pendant la publication d'un gros fichier resté en attente."""
        self.commencer(mini=12)
        self.attendre('mesures écrites', lambda: self.tampons(4000))
        with open(os.path.join(self.d, self.tampons()[0]), 'rb') as f:
            mesures = f.read()
        self.coupure()
        jour, _ = self.gros_jour(mesures)
        fin = time.time()
        self.client.recues.clear()
        self.station()
        debut = time.time() + 2
        def en_cours():
            return self.fichiers(f'rinex/{jour}/.*tmp*') + self.fichiers(f'rinex/{jour}/.*part*') + self.fichiers(f'rinex/{jour}/*_MO.rnx*')
        self.attendre('publication en cours', en_cours, 40)
        self.bloquer()
        self.dit(delai=60)  # le calcul du fichier avance d'abord sans toucher au disque
        time.sleep(max(0, self.blocages[0][0] + BLOCAGE - time.time()))
        self.debloquer()
        self.revenu()
        self.attendre('gros fichier publié', lambda: [f for f in self.publies() if jour in f], 60)
        t = self.regler(False)
        self.ferme(t, 40)
        self.complet([(self.debut(), fin - 1.5), (debut, t)], 'les mesures reçues pendant ce temps sont là',
                     [f for f in self.publies() if jour not in f])
        self.tranquille()
        self.eteindre()

    def cas_envoi(self):
        """Pendant un envoi vers le dépôt."""
        self.muet(True)
        self.commencer(depot=True, heure_dans=14, mini=4)
        self.attendre('envoi de l\'heure fermée, tenu par le dépôt', self.appels)
        self.bloquer()
        self.muet(False)
        self.dit()
        time.sleep(max(0, self.blocages[0][0] + BLOCAGE - time.time()))
        self.debloquer()
        self.revenu()
        t = self.regler(False)
        self.ferme(t)
        self.tout_envoye()
        self.complet([(self.debut(), t)], 'tout y est')
        self.tranquille()
        self.eteindre()

    def cas_deborde(self):
        """Blocage plus long que la mémoire prévue : pertes par époques entières, comptées et dites."""
        self.commencer()
        self.r.remplir = 6000
        self.bloquer()
        self.attendre('pertes comptées', lambda: self.sortir(0)['lagged_frames'] > 0, 60)
        plein = time.time()
        time.sleep(4)
        self.r.remplir = 0
        time.sleep(3)
        self.debloquer()
        self.revenu()
        time.sleep(6)
        t = self.regler(False)
        self.ferme(t, 30)
        self.complet([(self.debut(), plein - 3), (self.blocages[0][1] + 3, t)], 'avant et après les pertes : complet')
        self.entier('autre', [(self.debut(), t)], 'autre disque : tout y est')
        perdues = self.sortir(0)['lagged_frames']
        with open(os.path.join(self.d, 'journal'), encoding='utf-8', errors='replace') as f:
            ligne = [x for x in f if 'répond de nouveau' in x]
        self.verifier(perdues > 0 and any(', 0 trames' not in x for x in ligne), f'{perdues} trames perdues, dites : {ligne[-1:]}')
        self.tranquille()
        self.eteindre()

    def cas_page(self):
        """Toutes les demandes de la page qui touchent au disque, et un téléchargement en cours."""
        # Le disque est vu comme un disque de l'appareil : /api/system en mesure la place.
        sys_block, d = os.path.join(self.d, 'block'), os.stat(self.ici[0]).st_dev
        os.makedirs(os.path.join(sys_block, 'sdz'))
        for n, v in (('size', '800000'), ('dev', f'{os.major(d)}:{os.minor(d)}')):
            with open(os.path.join(sys_block, 'sdz', n), 'w', encoding='ascii') as f:
                f.write(v + '\n')
        subprocess.run(['mount', '--bind', sys_block, '/sys/block'], check=True)
        sbin = os.path.join(self.d, 'sbin')  # smartctl attend aussi un disque qui ne répond plus
        os.mkdir(sbin)
        with open(os.path.join(sbin, 'smartctl'), 'w', encoding='ascii') as f:
            f.write(f'#!/bin/sh\necho 1 >> {self.d}/smartctl\n[ ! -e {self.liste} ] || exec sleep 30\necho "{{}}"\n')
        os.chmod(f.name, 0o755)
        subprocess.run(['mount', '--bind', sbin, '/usr/sbin'], check=True)
        self.commencer(heure_dans=14, mini=4)
        self.attendre('heure fermée publiée', self.publies)

        def place():
            vols = [v for k in self.lire('/api/system')['storage']['disks'] for v in k['volumes']]
            return [v['total_bytes'] for v in vols if v['mount'].endswith('/rinex')]
        self.verifier(place() and place()[0] and self.fichiers('smartctl'), f'place et état du disque lus ({place()})')
        os.unlink(os.path.join(self.d, 'smartctl'))
        gros = os.path.join(self.ici[0], '20260101', 'gros.rnx.gz')
        os.mkdir(os.path.dirname(gros))
        with open(gros, 'wb') as f:
            f.truncate(200 << 20)
        fichier = '/api/records/file?pipeline=base&index=0&path=' + self.publies()[0].split('/', 1)[1]
        self.verifier(self.demander(fichier)[0] == 200, 'téléchargement, disque sain')
        c = socket.create_connection((HOTE, self.api))
        c.sendall(b'GET /api/records/file?pipeline=base&index=0&path=20260101/gros.rnx.gz HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n')
        lu = len(c.recv(65536))
        self.verifier(lu > 0, 'gros téléchargement commencé')
        self.bloquer()
        fin = []
        def suite():
            n = lu
            try:
                while d := c.recv(1 << 20):
                    n += len(d)
            except OSError:
                pass
            fin.append((n, time.time() - self.blocages[0][0]))
        threading.Thread(target=suite, daemon=True).start()
        demandes = [('/api/records', None), ('/api/records/push', None), (fichier, None),
                    (fichier.replace('/file?', '/check?'), None),
                    ('/api/records/delete', {'pipeline': 'base', 'index': 0, 'path': '20260101'}),
                    ('/api/records/purge', {'older_than_days': 30, 'preview': True}),
                    ('/api/records/purge', {'older_than_days': 30, 'confirm': True})]
        for tour, borne in ((1, 15), (2, 1)):  # quatre fils à la fois : deux attentes de 7 s au plus
            vues = [None] * len(demandes)
            def une(k):
                vues[k] = self.demander(*demandes[k])
            fils = [threading.Thread(target=une, args=(k,)) for k in range(len(demandes))]
            for x in fils:
                x.start()
            for x in fils:
                x.join()
            for (r, _), v in zip(demandes, vues):
                self.verifier(v[0] == 503 and b'disk_silent' in v[2] and v[1] < borne * self.o.lent,
                              f'demande {tour} pendant le blocage : {r.split("?")[0]} {v[0]} en {v[1]:.1f} s')
        for r in ('/api/system', '/api/diagnostics', '/api/monitor', '/api/config', '/api/settings', '/api/backup'):
            v = self.demander(r)
            self.verifier(v[0] == 200 and v[1] < 8, f'pendant le blocage : {r} {v[0]} en {v[1]:.1f} s')
        self.verifier(not self.fichiers('smartctl'), 'disque muet : état pas demandé')
        self.attendre('téléchargement coupé', lambda: fin, 20)
        self.verifier(fin[0][0] < 200 << 20, f'téléchargement coupé, pas dit complet ({fin[0][0]} octets, {fin[0][1]:.0f} s)')
        self.debloquer()
        self.revenu()
        self.attendre('la page relit la liste', lambda: self.demander('/api/records')[0] == 200, 10)
        v = self.demander(fichier)
        with open(os.path.join(self.d, self.publies()[0]), 'rb') as f:
            self.verifier(v[2] == f.read(), 'téléchargement identique au fichier')
        # Fichier raccourci pendant son envoi : connexion fermée, jamais un fichier dit complet.
        os.makedirs(os.path.dirname(gros), exist_ok=True)
        with open(gros, 'wb') as f:
            f.truncate(200 << 20)
        with socket.create_connection((HOTE, self.api)) as c:
            c.sendall(b'GET /api/records/file?pipeline=base&index=0&path=20260101/gros.rnx.gz HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n')
            n = len(c.recv(65536))
            os.truncate(gros, 100 << 20)
            c.settimeout(20)
            try:
                while d := c.recv(1 << 20):
                    n += len(d)
                fini = True
            except (TimeoutError, OSError) as e:
                fini = not isinstance(e, TimeoutError)
        self.verifier(fini and n < 200 << 20, f'fichier raccourci pendant l\'envoi : connexion fermée ({n} octets)')
        self.tranquille()
        self.eteindre()


def jouer(o, nom):
    c = Muet(o, nom)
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
    a.add_argument('--muet', required=True, help='disque_muet.so')
    a.add_argument('--cas')
    a.add_argument('--taille', type=int, default=86400, help='époques du gros fichier')
    a.add_argument('--lent', type=int, default=1, help='délais multipliés')
    o = a.parse_args()
    if o.cas:
        return 1 if jouer(o, o.cas) else 0
    noms = [n[4:] for n in Muet.__dict__ if n.startswith('cas_')]
    rouges, commun = 0, sys.argv[1:]
    for lot in (noms[:7], noms[7:]):  # par moitiés : quatre cœurs
        fils = [subprocess.Popen([sys.executable, '-I', os.path.abspath(__file__), *commun, '--cas', n],
                                 stdout=subprocess.PIPE) for n in lot]
        for f in fils:
            sys.stdout.write(f.communicate()[0].decode('utf-8', 'replace'))
            sys.stdout.flush()
            rouges += f.returncode != 0
    print(f'disque qui ne répond plus : {len(noms)} cas, {rouges} en écart')
    return 1 if rouges else 0


if __name__ == '__main__':
    sys.exit(main())

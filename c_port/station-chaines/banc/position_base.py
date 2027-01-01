#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Position de la base (1005, 1006) : le verdict de chaque sortie, avec la vraie Station C.

    python3 -I position_base.py --station <rtkc-station> --faux-recepteur <faux_recepteur> [--duree 140]

Tout tourne sur 127.0.0.1 : six Stations, vingt-six chaînes, des faux récepteurs (observations simulées
de `faux_recepteur rtcm`, 1005 et 1019 écrites ici) et des faux casters NTRIP 1. Tous les cas courent en
même temps. Le temps compte à partir du moment où chaque Station répond et a joint ses récepteurs : rien
n'est émis avant, une machine lente au lancement ne change donc pas le résultat. `/api/vigie/rtcm` est lu chaque seconde, et chaque verdict lu (`base_position`) est comparé à
ce qui est permis à cet instant (table CAS) : un verdict faux, même passager, fait échouer l'essai.

La durée tient aux délais de la Station : 30 s (récepteur muet), 60 s (démarrage) et 120 s (position qui ne
part plus). Il faut dépasser le dernier pour voir qu'une position rare n'est pas dite manquante.

Code de sortie : 0 si tout est conforme, 1 sinon. Rien n'est envoyé à un récepteur."""
import argparse
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request

HOTE = '127.0.0.1'
ENVOYEE = 'envoyée'
# Premières secondes : la Station lit ses récepteurs et joint ses casters.
DEBUT = {'no_data', 'waiting', 'not_connected', 'pending', ENVOYEE}
DEBUT_ALIM = DEBUT - {'no_data'} | {'source_chain'}  # derrière une autre chaîne, jamais « vérifiez le câble »
FIN = 10 ** 6
# Verdicts permis, par sortie : (de, à) en secondes depuis le départ ; les intervalles se suivent.
CAS = {
    # caster qui accepte sans répondre, caster qui ne décroche pas, port fermé : jamais « en attente »
    'MUET': [(0, 6, {'no_data', 'waiting', 'not_connected'}), (6, FIN, {'not_connected'})],
    'PLEIN': [(0, 6, {'no_data', 'waiting', 'not_connected'}), (6, FIN, {'not_connected'})],
    'FERME': [(0, 6, {'no_data', 'waiting', 'not_connected'}), (6, FIN, {'not_connected'})],
    # des trames, mais pas d'observations : 1005 et 1019, puis position réglée et 1019 seule
    'SANSOBS': [(0, 6, {'no_data', 'waiting'}), (6, 28, {'waiting'}), (28, 40, {'waiting', 'no_observations'}), (40, FIN, {'no_observations'})],
    'DECL1019': [(0, 6, {'no_data', 'waiting'}), (6, 28, {'waiting'}), (28, 40, {'waiting', 'no_observations'}), (40, FIN, {'no_observations'})],
    # filtre de la chaîne : keep_types sans position ; drop_types derrière une autre chaîne, dont la
    # position est réglée ; drop_types sur la 1005 qu'envoie le récepteur (sue dès qu'elle est reçue)
    'GARDE': [(0, FIN, {'chain_filter'})],
    'FILTRE': [(0, FIN, {'chain_filter'})],
    'FILTRE5': [(0, 10, DEBUT | {'chain_filter'}), (10, FIN, {'chain_filter'})],
    'FILTRE5B': [(0, 10, DEBUT_ALIM | {'chain_filter'}), (10, FIN, {'chain_filter'})],
    # position ajoutée toutes les 300 s : ici, sur une sortie qui ne garde qu'elle, par l'autre chaîne, et
    # sur une chaîne qui ne sort qu'elle (la session se ferme d'elle-même faute de trames à envoyer)
    'LENT': [(0, 10, DEBUT), (10, FIN, {ENVOYEE})],
    'LENT5': [(0, 10, DEBUT), (10, FIN, {ENVOYEE})],
    'ALIMPOS': [(0, 10, DEBUT_ALIM), (10, FIN, {ENVOYEE})],
    'REPOS': [(0, 10, DEBUT), (10, FIN, {ENVOYEE})],
    # 1005 du récepteur toutes les 20 s, puis une seule en deux minutes, puis arrêtée à 8 s
    'R20': [(0, 28, DEBUT), (28, FIN, {ENVOYEE})],
    'RARE': [(0, 10, DEBUT), (10, FIN, {ENVOYEE})],
    'ARRET5': [(0, 10, DEBUT), (10, 118, {ENVOYEE}), (118, 134, {ENVOYEE, 'stale'}), (134, FIN, {'stale'})],
    # récepteur coupé à 30 s ; caster coupé à 30 s ; caster coupé à 35 s et revenu à 60 s
    'SILENCE': [(0, 10, DEBUT), (10, 56, {ENVOYEE}), (56, 68, {ENVOYEE, 'receiver_silent'}), (68, FIN, {'receiver_silent'})],
    'COUPE': [(0, 10, DEBUT), (10, 29, {ENVOYEE}), (29, 36, {ENVOYEE, 'not_connected'}), (36, FIN, {'not_connected'})],
    'RETOUR': [(0, 18, DEBUT), (18, 34, {ENVOYEE}), (34, 41, {ENVOYEE, 'not_connected'}), (41, 59, {'not_connected'}),
               (59, 120, {ENVOYEE, 'not_connected', 'pending'}), (120, FIN, {ENVOYEE})],
    # jamais de 1005, position non réglée : chaîne alimentée par une autre, puis cette autre
    'ALIM': [(0, 6, {'source_chain', 'waiting'}), (6, 56, {'waiting'}), (56, 70, {'waiting', 'source_chain'}), (70, FIN, {'source_chain'})],
    'SANSPOS': [(0, 6, {'no_data', 'waiting'}), (6, 56, {'waiting'}), (56, 70, {'waiting', 'not_declared'}), (70, FIN, {'not_declared'})],
    # chaîne alimentée par une autre, qui est suspendue, ou dont le récepteur n'envoie pas d'observations
    'ALIMSUSP': [(0, FIN, {'source_chain'})],
    'ALIMOBS': [(0, FIN, {'source_chain'})],
    # observations arrêtées à 30 s, la 1005 continue : la Station abandonne ce récepteur après 10 s, ou
    # garde son flux 300 s (failover_after_s) et la position part toujours
    'PERDOBS': [(0, 10, DEBUT), (10, 56, {ENVOYEE}), (56, 76, {ENVOYEE, 'no_observations'}), (76, FIN, {'no_observations'})],
    'PERDOBS3': [(0, 10, DEBUT), (10, FIN, {ENVOYEE})],
    # récepteur coupé à 30 s, à côté d'une entrée de complément (éphémérides) qui parle toujours
    'COMPLEM': [(0, 10, DEBUT), (10, 56, {ENVOYEE}), (56, 68, {ENVOYEE, 'receiver_silent'}), (68, FIN, {'receiver_silent'})],
    # session fermée faute de trames (position seule, toutes les 40 s), puis caster coupé à 37 s
    'REPOSCPE': [(0, 10, DEBUT), (10, 39, {ENVOYEE}), (39, 52, {ENVOYEE, 'pending', 'not_connected'}), (52, FIN, {'not_connected'})],
}
SANS_1005 = {'SANSOBS', 'DECL1019', 'GARDE', 'FILTRE', 'FILTRE5', 'FILTRE5B', 'ALIM', 'SANSPOS', 'ALIMSUSP', 'ALIMOBS'}  # le caster n'en reçoit aucune
REGLAGE = {'GARDE', 'FILTRE', 'FILTRE5', 'FILTRE5B'}  # seules sorties marquées dans /api/status


def crc24(b):
    c = 0
    for x in b:
        c ^= x << 16
        for _ in range(8):
            c <<= 1
            if c & 0x1000000:
                c ^= 0x1864CFB
    return c.to_bytes(3, 'big')


def trame(champs):
    v = n = 0
    for val, w in champs:
        v, n = v << w | val & (1 << w) - 1, n + w
    r = -n % 8
    corps = (v << r).to_bytes((n + r) // 8, 'big')
    b = b'\xd3' + len(corps).to_bytes(2, 'big') + corps
    return b + crc24(b)


T1005 = trame([(1005, 12), (7, 12), (0, 6), (1, 1), (1, 1), (1, 1), (0, 1), (42000000000, 38), (0, 1), (0, 1),
               (1700000000, 38), (0, 2), (47800000000, 38)])
T1019 = trame([(1019, 12), (3, 6)] + [(0, 8)] * 58 + [(0, 6)])


def trames(tampon):
    """Trames complètes d'un tampon (bytearray, vidé au fur et à mesure)."""
    while len(tampon) >= 6:
        if tampon[0] != 0xD3:
            del tampon[0]
            continue
        n = ((tampon[1] & 3) << 8 | tampon[2]) + 6
        if len(tampon) < n:
            return
        f = bytes(tampon[:n])
        del tampon[:n]
        yield f[3] << 4 | f[4] >> 4, f


class Banc:
    def __init__(self, station, faux, dossier):
        self.station, self.faux, self.dossier = station, faux, dossier
        self.t0, self.depart, self.joints = 0.0, threading.Event(), []
        self.procs, self.garde, self.abonnes, self.recues = [], [], [], {}
        self.dernier_port = 21000

    def t(self):
        """Secondes depuis le départ, 0 avant."""
        return time.monotonic() - self.t0 if self.depart.is_set() else 0.0

    def partir(self, ports):
        """Départ une fois que chaque Station répond et a joint chacun de ses récepteurs."""
        fin = time.monotonic() + 120
        for port in ports:
            while True:
                try:
                    self.lire(port, '/api/vigie/rtcm')
                    break
                except OSError:
                    if time.monotonic() > fin:
                        raise SystemExit('une Station ne répond pas') from None
                    time.sleep(0.1)
        while not all(self.joints):
            if time.monotonic() > fin:
                raise SystemExit('un faux récepteur n\'a pas été joint par sa Station')
            time.sleep(0.1)
        self.t0 = time.monotonic()
        self.depart.set()

    def port(self):
        """Port d'écoute libre, jamais rendu deux fois et hors de la plage où le noyau prend les siens :
        un faux récepteur ou une connexion ne peut pas l'occuper avant la Station."""
        while True:
            self.dernier_port += 1
            with socket.socket() as s:
                try:
                    s.bind((HOTE, self.dernier_port))
                    return self.dernier_port
                except OSError:
                    continue

    @staticmethod
    def tache(f, *a):
        threading.Thread(target=f, args=a, daemon=True).start()

    def observations(self):
        """Un seul flux simulé, dont les observations (MSM) sont recopiées à chaque faux récepteur."""
        p = self.port()
        self.procs.append(subprocess.Popen([self.faux, 'rtcm', '12471', str(p)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        for _ in range(100):
            try:
                s = socket.create_connection((HOTE, p))
                break
            except OSError:
                time.sleep(0.1)
        else:
            raise SystemExit('faux récepteur injoignable')

        def lire():
            b = bytearray()
            while d := s.recv(65536):
                b += d
                for ty, f in trames(b):
                    if 1071 <= ty <= 1137:
                        for x in list(self.abonnes):
                            x(f)
        self.tache(lire)

    def recepteur(self, msm=True, pos=lambda k: True, extra=(), stop=FIN, stop_obs=FIN, lu=True):
        """Port d'un faux récepteur : observations (jusqu'à `stop_obs`), 1005 aux secondes voulues, silence
        après `stop`. `lu` : la Station doit le joindre (faux derrière une chaîne suspendue)."""
        ecoute = socket.create_server((HOTE, 0))
        clients = []
        if lu:
            self.joints.append(clients)

        def accepter():
            while True:
                clients.append(ecoute.accept()[0])

        def envoyer(b):
            for c in list(clients) if self.t() < stop else ():
                try:
                    c.sendall(b)
                except OSError:
                    clients.remove(c)

        def observer(b):
            if self.depart.is_set() and self.t() < stop_obs:
                envoyer(b)

        def cadence():
            self.depart.wait()
            k = 0
            while True:
                time.sleep(1)
                k += 1
                for e in extra:
                    envoyer(e)
                if pos(k):
                    envoyer(T1005)
        self.tache(accepter)
        self.tache(cadence)
        if msm:
            self.abonnes.append(observer)
        return ecoute.getsockname()[1]

    def caster(self, nom, mode='bon', stop=FIN, retour=FIN):
        """Port d'un faux caster NTRIP 1 ; compte les types qu'il reçoit."""
        compte = self.recues.setdefault(nom, {})
        s = socket.socket()
        if mode == 'ferme':  # port gardé sans écoute : toujours refusé, et personne d'autre ne peut le prendre
            s.bind((HOTE, 0))
            self.garde.append(s)
            return s.getsockname()[1]
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        s.bind((HOTE, self.port()))  # port réservé à l'essai : un caster coupé le retrouve à son retour
        s.listen(0 if mode == 'plein' else 8)
        p = s.getsockname()[1]
        self.garde.append(s)
        if mode == 'plein':  # file d'accueil pleine : la connexion ne s'établit jamais
            for _ in range(3):
                c = socket.socket()
                c.setblocking(False)
                c.connect_ex((HOTE, p))
                self.garde.append(c)
            return p

        def session(c):
            entete = b''
            while b'\r\n\r\n' not in entete and (d := c.recv(4096)):
                entete += d
            if mode == 'muet':
                self.garde.append(c)
                return
            c.sendall(b'ICY 200 OK\r\n\r\n')
            c.settimeout(0.5)
            b = bytearray(entete.partition(b'\r\n\r\n')[2])
            while not stop <= self.t() < retour:
                try:
                    d = c.recv(65536)
                except TimeoutError:
                    continue
                except OSError:
                    break
                if not d:
                    break
                b += d
                for ty, _ in trames(b):
                    compte[ty] = compte.get(ty, 0) + 1
            c.close()

        def accepter(e):
            while True:
                try:
                    self.tache(session, e.accept()[0])
                except OSError:
                    return

        def coupure():
            self.depart.wait()
            time.sleep(max(0, stop - self.t()))
            s.shutdown(socket.SHUT_RDWR)
            s.close()
            if retour < FIN:
                time.sleep(max(0, retour - self.t()))
                e = socket.socket()
                e.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                e.bind((HOTE, p))
                e.listen(8)
                accepter(e)
        self.tache(accepter, s)
        if stop < FIN:
            self.tache(coupure)
        return p

    def lancer(self, nom, chaines):
        """Une Station : [(id, entrée, reste de la chaîne, [(point de montage, port, options)])]."""
        d = os.path.join(self.dossier, nom)
        os.makedirs(os.path.join(d, 'secrets'))
        port = self.port()
        t = f'[station]\nname = "essai"\n[api]\nlisten = "{HOTE}:{port}"\n'
        for cid, entree, reste, sorties in chaines:
            cles, reste = (reste, '') if reste and not reste.startswith('[') else ('', reste)  # clés de la chaîne, ou tables
            t += f'[[pipeline]]\nid = "{cid}"\n{cles}[[pipeline.input]]\n{entree}\n{reste}\n'
            for mp, p, opt in sorties:
                t += (f'[[pipeline.output]]\nkind = "ntrip"\nhost = "{HOTE}"\nport = {p}\nmountpoint = "{mp}"\nversion = 1\n'
                      f'password_file = "secrets/s"\n{opt}\n')
        for chemin, texte in (('secrets/s', 'factice'), ('station.toml', t)):
            with open(os.path.join(d, chemin), 'w', encoding='utf-8') as f:
                f.write(texte)
            os.chmod(os.path.join(d, chemin), 0o600)
        with open(os.path.join(d, 'journal'), 'wb') as j:
            self.procs.append(subprocess.Popen([self.station, '--config', os.path.join(d, 'station.toml')], cwd=d, stdout=j,
                                               stderr=subprocess.STDOUT))
        return port

    def lire(self, port, chemin):
        with urllib.request.urlopen(f'http://{HOTE}:{port}{chemin}', timeout=5) as r:
            return json.load(r)


def stations(b):
    def tcp(**o):
        return f'kind = "tcp"\naddress = "{HOTE}:{b.recepteur(**o)}"'

    def bon(nom, opt='', **o):
        return nom, b.caster(nom, **o), opt

    def jamais(k):
        return False

    def reglee(s):
        return f'[pipeline.station]\nstation_id = 0\nllh = [45.1, 5.7, 312.4]\ninject_every_s = {s}\n'
    return [
        b.lancer('un', [
            ('casters', tcp(), '', [bon('MUET', mode='muet'), bon('PLEIN', mode='plein'), bon('FERME', mode='ferme')]),
            ('sansobs', tcp(msm=False, extra=(T1019,)), '', [bon('SANSOBS')]),
            ('alimobs', 'kind = "chain"\nid = "sansobs"', '', [bon('ALIMOBS')]),
            ('garde', tcp(), '[pipeline.filter]\nkeep_types = [1077]\n', [bon('GARDE')]),
            ('lent', tcp(pos=jamais), reglee(300), [bon('LENT'), bon('LENT5', 'keep_types = [1005]')])]),
        b.lancer('deux', [
            ('coupe', tcp(), '', [bon('COUPE', stop=30)]),
            ('silence', tcp(stop=30), '', [bon('SILENCE')]),
            # la position réglée ici ne sert pas : c'est celle de l'autre chaîne qui compte
            ('alim', 'kind = "chain"\nid = "sanspos"', reglee(10), [bon('ALIM')]),
            ('sanspos', tcp(pos=jamais), '', [bon('SANSPOS')])]),
        b.lancer('trois', [
            ('r20', tcp(pos=lambda k: k % 20 == 0), '', [bon('R20')]),
            ('rare', tcp(pos=lambda k: k in (5, 135)), '', [bon('RARE')]),
            ('arret', tcp(pos=lambda k: k < 9), '', [bon('ARRET5')]),
            ('declobs', tcp(msm=False, pos=jamais, extra=(T1019,)), reglee(10), [bon('DECL1019')])]),
        b.lancer('quatre', [
            ('donneur', tcp(pos=lambda k: k % 10 == 0), reglee(300), [bon('RETOUR', stop=35, retour=60)]),
            ('alimpos', 'kind = "chain"\nid = "seul"', '', [bon('ALIMPOS')]),
            ('seul', tcp(pos=jamais), reglee(300), []),
            ('filtre', 'kind = "chain"\nid = "donneur"', '[pipeline.filter]\ndrop_types = [1005]\n', [bon('FILTRE')])]),
        b.lancer('cinq', [
            ('source', tcp(), '[pipeline.filter]\ndrop_types = [1005]\n', [bon('FILTRE5')]),
            ('derriere', 'kind = "chain"\nid = "source"', '[pipeline.filter]\ndrop_types = [1005]\n', [bon('FILTRE5B')]),
            ('repos', tcp(pos=jamais), reglee(300) + '[pipeline.filter]\nkeep_types = [1005]\n', [bon('REPOS')])]),
        b.lancer('six', [
            ('suspendu', tcp(lu=False), 'enabled = false\n', []),
            ('alimsusp', 'kind = "chain"\nid = "suspendu"', '', [bon('ALIMSUSP')]),
            ('perdobs', tcp(stop_obs=30), '', [bon('PERDOBS')]),
            ('perdobs3', tcp(stop_obs=30), 'failover_after_s = 300\n', [bon('PERDOBS3')]),
            ('complem', tcp(stop=30) + '\n[[pipeline.input]]\n' + tcp(msm=False, pos=jamais, extra=(T1019,)) + '\nrole = "ephemeris"',
             '', [bon('COMPLEM')]),
            ('reposcpe', tcp(pos=jamais), reglee(40) + '[pipeline.filter]\nkeep_types = [1005]\n', [bon('REPOSCPE', stop=37)])]),
    ]


def coherent(p, t):
    """Forme d'un verdict : raison seulement si non envoyée ; âge et date présents ensemble, et plausibles."""
    age = p['age_ms']
    if p['sent'] is not (p['reason'] is None) or (age is None) is not (p['last_ms'] is None) or (p['sent'] and age is None):
        return False
    return age is None or (0 <= age <= (t + 5) * 1000 and abs(time.time() * 1000 - p['last_ms'] - age) < 5000)


def suivre(b, ports, duree):
    """Verdicts lus chaque seconde : suite des changements, lectures par sortie, écarts."""
    suites, lectures, ages, ecarts = {}, {}, {}, []
    b.partir(ports)  # les casters et les récepteurs comptent depuis ici aussi
    while (t := b.t()) < duree:
        for port in ports:
            try:
                sorties = b.lire(port, '/api/vigie/rtcm')['outputs']
            except OSError as e:
                if t > 6:
                    ecarts.append(f'{t:.0f} s : /api/vigie/rtcm ne répond pas ({e})')
                continue
            t = b.t()
            for o in sorties:
                mp, p = o['mountpoint'], o['base_position']
                v = ENVOYEE if p['sent'] else p['reason']
                lectures[mp] = lectures.get(mp, 0) + 1
                if p['sent']:
                    ages[mp] = max(ages.get(mp, 0), p['age_ms'] or 0)
                s = suites.setdefault(mp, [])
                if not s or s[-1][1] != v:
                    s.append((round(t), v))
                permis = next(x for de, a, x in CAS[mp] if de <= t < a)
                if v not in permis:
                    ecarts.append(f'{mp}, {t:.0f} s : {v}, attendu {" ou ".join(sorted(permis))}')
                if not coherent(p, t):
                    ecarts.append(f'{mp}, {t:.0f} s : verdict mal formé {p}')
        time.sleep(1)
    return suites, lectures, ages, ecarts


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--station', required=True)
    a.add_argument('--faux-recepteur', required=True)
    a.add_argument('--duree', type=int, default=140)
    o = a.parse_args()
    dossier = tempfile.mkdtemp(prefix='position-base-')
    b = Banc(os.path.abspath(o.station), os.path.abspath(o.faux_recepteur), dossier)
    ecarts = []
    try:
        b.observations()
        ports = stations(b)
        suites, lectures, ages, ecarts = suivre(b, ports, o.duree)
        for mp in CAS:
            print(f'{mp:9} {lectures.get(mp, 0):4} lectures  ' + ', '.join(f'{v} ({t} s)' for t, v in suites.get(mp, [])))
            if lectures.get(mp, 0) < o.duree / 3:
                ecarts.append(f'{mp} : {lectures.get(mp, 0)} lectures seulement en {o.duree} s')
            n = b.recues[mp].get(1005, 0)
            attendue = any(v == ENVOYEE for _, v in suites.get(mp, []))
            if attendue is not (n > 0) or (mp in SANS_1005 and n):
                ecarts.append(f'{mp} : {n} position(s) reçue(s) par le caster, « envoyée » {"dite" if attendue else "jamais dite"}')
        # Le cas qui compte : une position de plus de deux minutes reste « envoyée », avec son âge.
        for mp in ('LENT', 'LENT5', 'ALIMPOS', 'REPOS', 'RARE'):
            if ages.get(mp, 0) <= 120000:
                ecarts.append(f'{mp} : âge maximal {ages.get(mp, 0)} ms, plus de 120000 attendu')
        # /api/status : seulement quand un réglage retire la position, et sans l'âge.
        for port in ports:
            for c in b.lire(port, '/api/status')['pipelines']:
                for s in c['outputs']:
                    mp, p = s['label'].split('/')[-1].split()[0], s.get('base_position')
                    if mp not in CAS or (p is not None) is not (mp in REGLAGE) or (p and set(p) != {'sent', 'reason', 'type', 'count', 'last_ms'}):
                        ecarts.append(f'/api/status, {s["label"]} : base_position {p}')
        for p in b.procs:
            if p.poll() is not None:
                ecarts.append(f'un programme s\'est arrêté tout seul (code {p.returncode})')
    finally:
        for p in b.procs:
            p.terminate()
        for p in b.procs:
            try:
                p.wait(15)
            except subprocess.TimeoutExpired:
                p.kill()
        shutil.rmtree(dossier, ignore_errors=True)
    for e in ecarts[:40]:
        print('ÉCART', e)
    print(f'position de la base : {len(CAS)} sorties, {len(ecarts)} écarts')
    return 1 if ecarts else 0


if __name__ == '__main__':
    sys.exit(main())

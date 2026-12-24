#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Sortie série : jamais de vieilles corrections, avec la vraie Station C.

    python3 -I serie_age.py --station <rtkc-station> --ecriture-courte <ecriture_courte.so>

Tout tourne sur 127.0.0.1 et sur des pseudo-terminaux : un faux récepteur TCP envoie des trames
numérotées et datées, une Station les écrit sur trois ports série. L'âge maximal est réglé à 3 s.

- ARRETE : la sortie du port est suspendue (tcflow), puis reprise ;
- PLEIN : plus personne ne lit le port, dont le tampon se remplit, puis la lecture reprend ; ce
  port n'accepte que 8 octets par écriture (ecriture_courte.c) et se bloque en pleine trame ;
- LENT : le port est lu deux fois moins vite que le flux, pendant tout l'essai.

Critères : aucune trame coupée (le flux relu n'est fait que de trames entières au CRC juste) ; âge
de chaque trame borné, hors de ce que le système tenait déjà quand le port s'est bloqué ; toute trame
perdue est comptée ; `/api/status` dit « en retard » pendant le blocage et plus après ; un épisode
de retard fait une seule ligne au journal.

Deux autres Stations tournent ensuite ensemble, avec un flux plus rare :

- EPOQUE (âge maximal 2 s) : une époque par seconde sur un port lu deux fois trop lentement ;
- RARE (2 s) : une trame toutes les 4 s, port arrêté ; puis la source se tait et le port reprend ;
- FILE (600 s) : port arrêté, plus de trames que la file n'en garde, bien avant l'âge maximal ;
- DEBRANCHE (600 s) : port arrêté, puis retiré alors que des trames attendent.

Code de sortie : 0 si tout est conforme, 1 sinon. Rien n'est envoyé à un récepteur."""
import argparse
import json
import os
import pty
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import termios
import threading
import time
import tty
import urllib.request

HOTE = '127.0.0.1'
AGE_MAX = 3.0
MARGE = 1.5         # charge de la machine : la Station et ce programme partagent le processeur
CADENCE = 0.01      # une trame toutes les 10 ms, environ 40 ko/s
CORPS = 400
DEBIT_LENT = 20000  # octets lus par seconde sur LENT
BLOCAGE = 17.0      # secondes : bien plus que l'âge maximal
NOMS = ('ARRETE', 'PLEIN', 'LENT')
DEBIT_EPOQUE = 4000  # octets lus par seconde sur EPOQUE, pour environ 8 ko/s de flux
FILE_CAP = 2048     # trames gardées par la file d'une sortie (BTX_CAP)
CALME = 10          # secondes sans perte avant la fin d'un épisode de retard (SER_CALM_MS)
TABLE = []
for _i in range(256):
    _c = _i << 16
    for _ in range(8):
        _c = _c << 1 ^ (0x1864CFB if _c & 0x800000 else 0)
    TABLE.append(_c & 0xFFFFFF)


def crc24(b):
    c = 0
    for x in b:
        c = (c << 8 & 0xFFFFFF) ^ TABLE[c >> 16 ^ x]
    return c.to_bytes(3, 'big')


def trame(numero, corps=CORPS):
    """MSM7 GPS factice : type 1077, station 7, heure de la semaine, puis le numéro à la fin."""
    tow = int((time.time() + 18 - 315964800) * 1000) % 604800000
    tete = (1077 << 52 | 7 << 40 | tow << 10).to_bytes(8, 'big')
    corps = tete + bytes(corps - 12) + numero.to_bytes(4, 'big')
    b = b'\xd3' + len(corps).to_bytes(2, 'big') + corps
    return b + crc24(b)


class Source:
    """Faux récepteur TCP ; retient l'instant d'envoi de chaque trame. `lot` trames par `cadence`
    secondes, ou seulement à la demande (`envoyer`) si la cadence est nulle."""

    def __init__(self, cadence=CADENCE, lot=1, corps=CORPS):
        self.cadence, self.lot, self.corps, self.relie = cadence, lot, corps, threading.Event()
        self.ecoute = socket.create_server((HOTE, 0))
        self.port = self.ecoute.getsockname()[1]
        self.envoi, self.fin = [], threading.Event()
        threading.Thread(target=self.emettre, daemon=True).start()

    def emettre(self):
        self.lien = self.ecoute.accept()[0]
        self.relie.set()
        while self.cadence and not self.fin.is_set():
            if not self.envoyer(self.lot):
                return
            self.fin.wait(self.cadence)
        time.sleep(60)

    def envoyer(self, n):
        for _ in range(n):
            f = trame(len(self.envoi), self.corps)
            self.envoi.append(time.monotonic())
            try:
                self.lien.sendall(f)
            except OSError:
                return False
        return True


class Port:
    """Pseudo-terminal : la Station écrit côté esclave, l'essai lit côté maître."""

    def __init__(self, nom, source, debit=0):
        self.nom, self.source, self.debit = nom, source, debit  # débit : octets lus par seconde (0 : tout)
        self.maitre, self.esclave = pty.openpty()
        tty.setraw(self.esclave)
        os.set_blocking(self.maitre, False)
        self.chemin = os.ttyname(self.esclave)
        self.lire, self.arret = threading.Event(), threading.Event()
        self.verrou = threading.Lock()
        self.tampon, self.recues, self.coupures = bytearray(), [], 0  # recues : (numéro, instant, âge)
        self.lire.set()
        self.fil = threading.Thread(target=self.boucle, daemon=True)
        self.fil.start()

    def boucle(self):
        t0, lus = time.monotonic(), 0
        while not self.arret.is_set():
            self.lire.wait(0.1)
            if not self.lire.is_set():
                continue
            quota = 65536
            if self.debit:
                quota = int((time.monotonic() - t0) * self.debit) - lus
            n = self.prendre(quota) if quota > 0 else 0
            lus += n
            if not n or self.debit:
                time.sleep(0.005)

    def prendre(self, quota):
        with self.verrou:
            try:
                b = os.read(self.maitre, quota)
            except (BlockingIOError, OSError):
                return 0
            self.tampon += b
            self.decouper()
            return len(b)

    def vider(self):
        """Lit tout ce que le système tient déjà ; rend le nombre d'octets."""
        n = 0
        while k := self.prendre(65536):
            n += k
        return n

    def decouper(self):
        b, t = self.tampon, time.monotonic()
        while len(b) >= 3:
            n = ((b[1] & 3) << 8 | b[2]) + 6
            if b[0] == 0xD3 and len(b) < n:
                return
            if b[0] != 0xD3 or crc24(b[:n - 3]) != bytes(b[n - 3:n]):
                self.coupures += 1
                del b[0]
                while b and b[0] != 0xD3:
                    del b[0]
                continue
            numero = int.from_bytes(b[n - 7:n - 3], 'big')
            if (b[3] << 4 | b[4] >> 4) == 1077 and numero < len(self.source.envoi):
                self.recues.append((numero, t, t - self.source.envoi[numero]))
            del b[:n]


def port_libre():
    with socket.socket() as s:
        s.bind((HOTE, 0))
        return s.getsockname()[1]


def etat(api):
    """Sorties de chaque chaîne."""
    with urllib.request.build_opener(urllib.request.ProxyHandler({})).open(f'http://{HOTE}:{api}/api/status', timeout=20) as r:
        return [p['outputs'] for p in json.load(r)['pipelines']]


def sorties(api):
    return dict(zip(NOMS, etat(api)[0]))


def retard(sortie):
    return (sortie.get('freshness') or {}).get('late', False)


def attendre(condition, delai):
    """Attend que la condition soit vraie ; rend la durée, ou None après `delai` secondes."""
    t0 = time.monotonic()
    while time.monotonic() - t0 < delai:
        if condition():
            return time.monotonic() - t0
        time.sleep(0.1)
    return None


class Station:
    """Vraie Station : une chaîne par source, une sortie série par port."""

    def __init__(self, binaire, dossier, age, chaines, env=None):
        os.mkdir(dossier)
        self.api, self.journal = port_libre(), os.path.join(dossier, 'journal')
        toml = f'version = 1\n[station]\nname = "essai"\n[api]\nlisten = "{HOTE}:{self.api}"\n'
        for k, (source, ports) in enumerate(chaines):
            toml += (f'[[pipeline]]\nid = "c{k}"\n[[pipeline.input]]\nkind = "tcp"\n'
                     f'address = "{HOTE}:{source.port}"\n')
            for x in ports:
                toml += f'[[pipeline.output]]\nkind = "serial"\ndevice = "{x.chemin}"\nbaud = 921600\n'
        config = os.path.join(dossier, 'station.toml')
        with open(config, 'w', encoding='utf-8') as f:
            f.write(toml)
        with open(os.path.join(dossier, 'vigie.json'), 'w', encoding='utf-8') as f:
            json.dump({'age_max_s': int(age)}, f)
        with open(self.journal, 'wb') as j:
            self.p = subprocess.Popen([binaire, '--config', config], cwd=dossier, env=env, stdout=j, stderr=j)

    def finir(self):
        """Arrête la Station ; rend son code de sortie et son journal."""
        if self.p.poll() is None:
            self.p.send_signal(signal.SIGCONT)
            self.p.terminate()
        code = self.p.wait(60)
        with open(self.journal, encoding='utf-8', errors='replace') as f:
            return code, f.read()


class Essai:
    def __init__(self):
        self.ecarts = 0

    def dire(self, ok, texte):
        print(('ok    ' if ok else 'ÉCART ') + texte, flush=True)
        self.ecarts += not ok

    def clore(self, station, ports, episodes):
        code, texte = station.finir()
        for x in ports:
            x.arret.set()
            x.fil.join(5)
        self.dire(code == 0, f'arrêt propre de la Station (code {code})')
        for x in episodes:
            n = texte.count(f'sortie série {x.chemin} : destination en retard')
            self.dire(n == 1, f'{x.nom} : un épisode de retard, {n} ligne(s) au journal')
        if self.ecarts:
            print(texte[-4000:])

    def jouer(self, binaire, courte, dossier):
        source = Source()
        ports = {n: Port(n, source, DEBIT_LENT if n == 'LENT' else 0) for n in NOMS}
        env = dict(os.environ, LD_PRELOAD=courte, ECRITURE_COURTE=ports['PLEIN'].chemin)
        env['ASAN_OPTIONS'] = ':'.join(x for x in (env.get('ASAN_OPTIONS'), 'verify_asan_link_order=0') if x)
        s = Station(binaire, os.path.join(dossier, 'a'), AGE_MAX, [(source, ports.values())], env)
        try:
            self.derouler(s.p, s.api, source, ports)
        finally:
            self.clore(s, ports.values(), (ports['ARRETE'], ports['LENT']))

    def jouer_rares(self, binaire, dossier):
        src = {'EPOQUE': Source(1.0, 20), 'RARE': Source(4.0), 'FILE': Source(0, corps=40), 'DEBRANCHE': Source(0)}
        q = {n: Port(n, x, DEBIT_EPOQUE if n == 'EPOQUE' else 0) for n, x in src.items()}
        s = Station(binaire, os.path.join(dossier, 'b'), 2, [(src[n], [q[n]]) for n in ('EPOQUE', 'RARE')])
        t = Station(binaire, os.path.join(dossier, 'c'), 600, [(src[n], [q[n]]) for n in ('FILE', 'DEBRANCHE')])
        try:
            if attendre(lambda: all(x.relie.is_set() for x in src.values()), 60) is None:
                raise SystemExit('les Stations ne se relient pas aux sources')
            self.derouler_rares(s, t, src, q)
        finally:
            self.clore(s, (q['EPOQUE'], q['RARE']), (q['EPOQUE'], q['RARE']))
            self.clore(t, (q['FILE'], q['DEBRANCHE']), (q['FILE'],))

    def derouler_rares(self, s, t, src, q):
        # FILE et DEBRANCHE : une trame passe, puis le port est arrêté.
        for n in ('FILE', 'DEBRANCHE'):
            src[n].envoyer(1)
        if attendre(lambda: all(q[n].recues for n in ('RARE', 'FILE', 'DEBRANCHE')), 30) is None:
            raise SystemExit('les Stations n\'écrivent pas sur les ports')
        for n in ('RARE', 'FILE', 'DEBRANCHE'):
            termios.tcflow(q[n].esclave, termios.TCOOFF)
        src['FILE'].envoyer(FILE_CAP + 500)
        src['DEBRANCHE'].envoyer(20)
        d = attendre(lambda: retard(etat(t.api)[0][0]), 20)
        o = etat(t.api)[0][0]
        self.dire(d is not None and o['lagged_frames'] > 0,
                  f'FILE pleine, port arrêté : en retard, {o["lagged_frames"]} trames perdues déjà comptées')

        # DEBRANCHE : le port disparaît ; 20 trames attendaient.
        os.close(q['DEBRANCHE'].esclave)
        q['DEBRANCHE'].arret.set()
        q['DEBRANCHE'].fil.join(5)
        os.close(q['DEBRANCHE'].maitre)
        attendre(lambda: etat(t.api)[1][0]['state'] == 'retry', 20)
        o = etat(t.api)[1][0]
        self.dire(o['state'] == 'retry' and o['lagged_frames'] == 20,
                  f'DEBRANCHE : état {o["state"]}, {o["lagged_frames"]} trames perdues comptées sur 20')

        # RARE : en retard dès la première trame écartée, sans interruption tant que le port est arrêté.
        d = attendre(lambda: retard(etat(s.api)[1][0]), 20)
        vus, fin = [], time.monotonic() + 3 * CALME
        while time.monotonic() < fin:
            vus.append(retard(etat(s.api)[1][0]))
            time.sleep(0.2)
        self.dire(d is not None and all(vus), f'RARE, port arrêté : en retard à chaque lecture ({sum(vus)}/{len(vus)})')
        src['RARE'].fin.set()
        time.sleep(3)
        termios.tcflow(q['RARE'].esclave, termios.TCOON)
        d = attendre(lambda: not retard(etat(s.api)[1][0]), CALME + 5)
        self.dire(d is not None, f'RARE : source muette, port repris : retard fini (après {d or 0:.1f} s)')

        termios.tcflow(q['FILE'].esclave, termios.TCOON)
        attendre(lambda: q['FILE'].recues[-1][0] == len(src['FILE'].envoi) - 1, 20)
        nums, o = [r[0] for r in q['FILE'].recues], etat(t.api)[0][0]
        perdues = len(src['FILE'].envoi) - len(nums)
        self.dire(perdues > 0 and perdues == o['lagged_frames'] and q['FILE'].coupures == 0,
                  f'FILE reprise : {perdues} trames perdues, {o["lagged_frames"]} comptées, {q["FILE"].coupures} coupure(s)')

    def derouler(self, p, api, source, ports):
        a, b, c = (ports[n] for n in NOMS)
        fin = time.monotonic() + 60
        while not all(len(x.recues) > 50 for x in (a, b, c)):
            if time.monotonic() > fin or p.poll() is not None:
                raise SystemExit('la Station n\'écrit pas sur les trois ports')
            time.sleep(0.1)
        time.sleep(1)
        o = sorties(api)
        self.dire(all('freshness' not in o[n] for n in ('ARRETE', 'PLEIN')), 'ports lus à temps : aucun retard affiché')

        termios.tcflow(a.esclave, termios.TCOOFF)
        b.lire.clear()
        time.sleep(BLOCAGE)
        o = sorties(api)
        for n in ('ARRETE', 'PLEIN'):
            f = o[n].get('freshness') or {}
            self.dire(f.get('late') is True and f.get('stale_frames', 0) > 0, f'{n} bloqué : en retard, pertes comptées {f}')

        # Ce que le système tenait avant la reprise est déjà sorti de la Station : lu à part.
        p.send_signal(signal.SIGSTOP)
        time.sleep(0.1)
        a.vider()
        tenu = b.vider()
        entamee = bool(b.tampon)
        i, j = len(a.recues), len(b.recues)
        p.send_signal(signal.SIGCONT)
        termios.tcflow(a.esclave, termios.TCOON)
        b.lire.set()
        time.sleep(AGE_MAX + 2)
        attendre(lambda: not any(retard(sorties(api)[n]) for n in ('ARRETE', 'PLEIN')), CALME)
        o = sorties(api)
        borne = AGE_MAX + MARGE
        # PLEIN : la première trame, déjà en partie écrite, est finie plutôt que coupée.
        for x, debut in ((a, i), (b, j + 1)):
            v = [r[2] for r in x.recues[debut:]]
            self.dire(bool(v) and max(v) <= borne,
                      f'{x.nom} repris : {len(v)} trames, la plus vieille de {max(v, default=0):.1f} s (au plus {borne:.1f} s)')
            self.dire(bool(v) and max(v[-50:]) < 1, f'{x.nom} : de nouveau à l\'heure ({max(v[-50:], default=0):.2f} s)')
            f = o[x.nom].get('freshness') or {}
            self.dire(f.get('late') is False and f.get('stale_frames', 0) > 0, f'{x.nom} : retard fini, pertes toujours affichées {f}')

        # Le blocage tombe rarement (une fois sur cinquante) juste entre deux trames : recommencer.
        for _ in range(5):
            if entamee:
                break
            b.lire.clear()
            time.sleep(AGE_MAX + 1)
            p.send_signal(signal.SIGSTOP)
            time.sleep(0.1)
            b.vider()
            entamee = bool(b.tampon)
            p.send_signal(signal.SIGCONT)
            b.lire.set()
            time.sleep(1)
        self.dire(entamee, 'PLEIN : bloqué en pleine trame')

        while time.monotonic() - source.envoi[0] < 35:
            time.sleep(0.2)
        v = [r[2] for r in c.recues if time.monotonic() - r[1] < 5]
        borne = AGE_MAX + tenu / DEBIT_LENT + MARGE
        self.dire(bool(v) and max(v) <= borne,
                  f'LENT : la plus vieille trame des 5 dernières secondes a {max(v, default=0):.1f} s (au plus {borne:.1f} s, dont '
                  f'{tenu} octets tenus par le système)')
        f = sorties(api)['LENT'].get('freshness') or {}
        self.dire(f.get('late') is True and f.get('stale_frames', 0) > 0, f'LENT : en retard, pertes comptées {f}')

        source.fin.set()
        time.sleep(1)
        o = sorties(api)
        for x in (a, b):
            nums = [r[0] for r in x.recues]
            perdues = nums[-1] - nums[0] + 1 - len(nums)
            f = o[x.nom].get('freshness') or {}
            comptees = f.get('stale_frames', 0) + o[x.nom]['lagged_frames']
            self.dire(nums == sorted(set(nums)) and perdues == comptees, f'{x.nom} : {perdues} trames perdues, {comptees} comptées')
            self.dire(nums[-1] == len(source.envoi) - 1, f'{x.nom} : dernière trame envoyée bien reçue')
        for x in (a, b, c):
            self.dire(x.coupures == 0, f'{x.nom} : {len(x.recues)} trames entières, {x.coupures} coupure(s)')


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--station', required=True)
    a.add_argument('--ecriture-courte', required=True)
    o = a.parse_args()
    e = Essai()
    dossier = tempfile.mkdtemp(prefix='serie-age-')
    try:
        e.jouer(os.path.abspath(o.station), os.path.abspath(o.ecriture_courte), dossier)
        e.jouer_rares(os.path.abspath(o.station), dossier)
    finally:
        shutil.rmtree(dossier, ignore_errors=True)
    print(f'sortie série, âge des corrections : {e.ecarts} écart(s)')
    sys.exit(1 if e.ecarts else 0)


main()

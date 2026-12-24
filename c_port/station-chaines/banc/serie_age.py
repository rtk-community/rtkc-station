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
perdue est comptée ; `/api/status` dit « en retard » pendant le blocage et plus après.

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


def trame(numero):
    """MSM7 GPS factice : type 1077, station 7, heure de la semaine, puis le numéro à la fin."""
    tow = int((time.time() + 18 - 315964800) * 1000) % 604800000
    tete = (1077 << 52 | 7 << 40 | tow << 10).to_bytes(8, 'big')
    corps = tete + bytes(CORPS - 12) + numero.to_bytes(4, 'big')
    b = b'\xd3' + len(corps).to_bytes(2, 'big') + corps
    return b + crc24(b)


class Source:
    """Faux récepteur TCP ; retient l'instant d'envoi de chaque trame."""

    def __init__(self):
        self.ecoute = socket.create_server((HOTE, 0))
        self.port = self.ecoute.getsockname()[1]
        self.envoi, self.fin = [], threading.Event()
        threading.Thread(target=self.emettre, daemon=True).start()

    def emettre(self):
        c = self.ecoute.accept()[0]
        while not self.fin.is_set():
            f = trame(len(self.envoi))
            self.envoi.append(time.monotonic())
            try:
                c.sendall(f)
            except OSError:
                return
            time.sleep(CADENCE)
        time.sleep(60)


class Port:
    """Pseudo-terminal : la Station écrit côté esclave, l'essai lit côté maître."""

    def __init__(self, nom, source):
        self.nom, self.source = nom, source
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
            if self.nom == 'LENT':
                quota = int((time.monotonic() - t0) * DEBIT_LENT) - lus
            n = self.prendre(quota) if quota > 0 else 0
            lus += n
            if not n or self.nom == 'LENT':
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


def sorties(api):
    with urllib.request.build_opener(urllib.request.ProxyHandler({})).open(f'http://{HOTE}:{api}/api/status', timeout=20) as r:
        o = json.load(r)['pipelines'][0]['outputs']
    return dict(zip(NOMS, o))


class Essai:
    def __init__(self):
        self.ecarts = 0

    def dire(self, ok, texte):
        print(('ok    ' if ok else 'ÉCART ') + texte, flush=True)
        self.ecarts += not ok

    def jouer(self, station, courte, dossier):
        source = Source()
        ports = {n: Port(n, source) for n in NOMS}
        api = port_libre()
        toml = (f'version = 1\n[station]\nname = "essai"\n[api]\nlisten = "{HOTE}:{api}"\n[[pipeline]]\nid = "base"\n'
                f'[[pipeline.input]]\nkind = "tcp"\naddress = "{HOTE}:{source.port}"\n')
        for n in NOMS:
            toml += f'[[pipeline.output]]\nkind = "serial"\ndevice = "{ports[n].chemin}"\nbaud = 921600\n'
        with open(os.path.join(dossier, 'station.toml'), 'w', encoding='utf-8') as f:
            f.write(toml)
        with open(os.path.join(dossier, 'vigie.json'), 'w', encoding='utf-8') as f:
            json.dump({'age_max_s': int(AGE_MAX)}, f)
        journal = os.path.join(dossier, 'journal')
        env = dict(os.environ, LD_PRELOAD=courte, ECRITURE_COURTE=ports['PLEIN'].chemin)
        env['ASAN_OPTIONS'] = ':'.join(x for x in (env.get('ASAN_OPTIONS'), 'verify_asan_link_order=0') if x)
        with open(journal, 'wb') as j:
            p = subprocess.Popen([station, '--config', os.path.join(dossier, 'station.toml')], cwd=dossier, env=env, stdout=j, stderr=j)
        try:
            self.derouler(p, api, source, ports)
        finally:
            if p.poll() is None:
                p.send_signal(signal.SIGCONT)
                p.terminate()
            code = p.wait(60)
            for x in ports.values():
                x.arret.set()
                x.fil.join(5)
            with open(journal, encoding='utf-8', errors='replace') as f:
                texte = f.read()
            if self.ecarts or code:
                print(texte[-4000:])
        self.dire(code == 0, f'arrêt propre de la Station (code {code})')
        n = texte.count(f'sortie série {ports["ARRETE"].chemin} : destination en retard')
        self.dire(n == 1, f'ARRETE : début du retard noté une fois au journal ({n})')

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
    finally:
        shutil.rmtree(dossier, ignore_errors=True)
    print(f'sortie série, âge des corrections : {e.ecarts} écart(s)')
    sys.exit(1 if e.ecarts else 0)


main()

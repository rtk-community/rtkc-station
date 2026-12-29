#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Parcours minimal récepteur → Station → caster → client, de bout en bout, sur 127.0.0.1.

    python3 -I parcours_minimal.py --station <rtkc-station> --faux-recepteur <faux_recepteur>
        [--scenario s1|lent] [--duree 120] [--chauffe 15] [--dossier D] [--port-base 25500]
        [--capture fichier.rtcm] [--resultat resultat.json]

Ce qui tourne (tout sur 127.0.0.1, aucun matériel, aucun service extérieur) :

- un faux récepteur : `faux_recepteur rtcm` (flux simulé MSM7 + éphémérides, graine fixe), ou le
  rejeu d'une capture figée (--capture : fichier écrit par une première passe avec
  --ecrire-capture) ;
- un relais instrumenté, que la Station lit comme un récepteur TCP : il date chaque trame RTCM au
  moment où il l'écrit vers la Station ;
- la vraie Station C, avec une configuration écrite ici (profil S1 : un récepteur, trois
  destinations NTRIP, un serveur TCP local) ;
- un faux caster NTRIP (sources NTRIP 1 `SOURCE` et NTRIP 2 `POST`, clients `GET`) qui date chaque
  trame reçue et la relaie à ses clients ;
- un client rover qui lit un point de montage du faux caster, et un client du serveur TCP local.

Ce qui est vérifié : chaque trame d'observation (MSM) envoyée par le récepteur après la chauffe
arrive, dans l'ordre, octet pour octet, CRC juste, à chaque destination et au rover ; l'état
rendu par /api/status. Ce qui est mesuré : retard ajouté par la Station (caster − relais) et de
bout en bout (rover − relais), p50/p95/p99/max ; CPU et mémoire du processus de la Station ;
durée des appels courts de l'interface (/api/status). Le protocole est dans
docs/mission/mesures-initiales.md.

Scénario « lent » : une des destinations NTRIP est un caster qui lit lentement (fenêtre TCP
réduite, quelques dizaines d'octets par seconde), un client du serveur TCP local lit lentement
lui aussi, et une destination vise un port fermé. On mesure l'âge des trames reçues par les
lecteurs lents et la fraîcheur des autres sorties (isolement). Critères (constat N1) : l'âge des
données que la Station garde pour une sortie (`freshness.pending_age_ms` de /api/status, relevé
chaque seconde) ne dépasse jamais l'âge maximal réglé (+ MARGE_MS d'ordonnancement) ; l'état « en
retard » (`freshness.late`) est vu sur les deux sorties lentes et jamais sur les sorties normales ;
les sorties normales gardent un retard p99 ≤ 20 ms, sans perte ; l'âge des trames lues par les
lecteurs lents reste borné (voir LECTEUR_MAX_S). --age-max N règle l'âge maximal (vigie.json).

Code de sortie : 0 si toutes les vérifications passent, 1 sinon, 2 sur erreur d'usage.
Outil d'essai seulement : il n'ouvre aucune connexion hors de 127.0.0.1 et n'envoie rien à un
vrai récepteur. Les mots de passe écrits sont factices (créés au lancement, jamais gardés)."""
import argparse
import hashlib
import json
import os
import secrets
import shutil
import signal
import socket
import statistics
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request

HOTE = '127.0.0.1'
CLK_TCK = os.sysconf('SC_CLK_TCK')


def mono_ns():
    return time.monotonic_ns()


# ---- RTCM 3 ------------------------------------------------------------------------------------

def crc24q(data):
    crc = 0
    for b in data:
        crc ^= b << 16
        for _ in range(8):
            crc <<= 1
            if crc & 0x1000000:
                crc ^= 0x1864CFB
    return crc & 0xFFFFFF


class Tramage:
    """Découpe un flux d'octets en trames RTCM 3 (0xD3, longueur, charge, CRC-24Q)."""

    def __init__(self):
        self.b = bytearray()
        self.crc_faux = 0
        self.ecartes = 0

    def pousser(self, x):
        self.b += x
        out = []
        while True:
            i = self.b.find(0xD3)
            if i < 0:
                self.ecartes += len(self.b)
                self.b.clear()
                break
            if i:
                self.ecartes += i
                del self.b[:i]
            if len(self.b) < 3:
                break
            n = ((self.b[1] & 3) << 8) | self.b[2]
            if len(self.b) < n + 6:
                break
            t = bytes(self.b[:n + 6])
            if n >= 2 and crc24q(t[:n + 3]) == int.from_bytes(t[n + 3:n + 6], 'big'):
                out.append(t)
                del self.b[:n + 6]
            else:
                self.crc_faux += 1
                del self.b[:1]
        return out


def type_de(t):
    return (t[3] << 4) | (t[4] >> 4)


def est_msm(ty):
    return 1071 <= ty <= 1137


def cle(t):
    """Clé d'appariement d'une trame MSM : type + charge sans l'identifiant de station (la
    Station peut le réécrire). None pour les autres trames (1005 réécrite, éphémérides répétées)."""
    ty = type_de(t)
    if not est_msm(ty):
        return None
    return hashlib.sha1(bytes([ty >> 8, ty & 0xFF]) + t[6:-3]).hexdigest()


# ---- Journal partagé des passages --------------------------------------------------------------

class Releve:
    """Pour chaque point d'observation : liste (clé, type, instant, trame) dans l'ordre d'arrivée."""

    def __init__(self):
        self.v = threading.Lock()
        self.points = {}
        self.types = {}
        self.crc = {}

    def noter(self, point, trame, t_ns):
        ty = type_de(trame)
        with self.v:
            self.points.setdefault(point, []).append((cle(trame), ty, t_ns, trame if est_msm(ty) else None))
            d = self.types.setdefault(point, {})
            d[ty] = d.get(ty, 0) + 1

    def crc_faux(self, point, n):
        with self.v:
            self.crc[point] = self.crc.get(point, 0) + n


R = Releve()
ARRET = threading.Event()

# Date d'arrivée dans le noyau du lecteur (SO_TIMESTAMPNS, horloge murale ramenée à l'horloge
# monotone) : sépare ce que la Station a gardé (et le réseau) du temps passé ensuite dans le tampon
# de réception du lecteur lent lui-même.
SO_TIMESTAMPNS = getattr(socket, 'SO_TIMESTAMPNS', 35)
ECART_MUR_MONO = time.time_ns() - time.monotonic_ns()


def datation_noyau(s):
    s.setsockopt(socket.SOL_SOCKET, SO_TIMESTAMPNS, 1)


def recv_date(s, n):
    """recv avec la date d'arrivée dans le noyau (ns, horloge monotone) ; None si absente."""
    x, anc, _, _ = s.recvmsg(n, socket.CMSG_SPACE(16))
    t = None
    for niv, typ, d in anc:
        if niv == socket.SOL_SOCKET and typ == SO_TIMESTAMPNS and len(d) >= 16:
            sec, ns = struct.unpack('qq', d[:16])
            t = sec * 1_000_000_000 + ns - ECART_MUR_MONO
    return x, t


def ecouteur(port, rcvbuf=None):
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    if rcvbuf:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, rcvbuf)
    s.bind((HOTE, port))
    s.listen(16)
    s.settimeout(0.5)
    return s


# ---- Récepteur : relais instrumenté ------------------------------------------------------------

class Relais(threading.Thread):
    """Écoute la Station (entrée TCP) ; lit le faux récepteur ou rejoue une capture ; date et
    transmet chaque trame. Écrit la capture si demandé."""

    def __init__(self, port, amont_port=None, capture=None, ecrire=None):
        super().__init__(daemon=True)
        self.ls = ecouteur(port)
        self.amont_port = amont_port
        self.capture = capture
        self.ecrire = open(ecrire, 'wb') if ecrire else None
        self.connexions = 0
        self.ecrites = 0

    def source(self):
        if self.capture:
            with open(self.capture, 'rb') as f:
                donnees = f.read()
            # Format : [8 octets : écart en µs depuis le début, gros-boutiste][trame RTCM], répété.
            enreg, i = [], 0
            while i + 8 <= len(donnees):
                dt = int.from_bytes(donnees[i:i + 8], 'big')
                i += 8
                n = ((donnees[i + 1] & 3) << 8) | donnees[i + 2]
                enreg.append((dt, donnees[i:i + n + 6]))
                i += n + 6
            t0 = mono_ns()
            for dt, tr in enreg:
                attente = t0 + dt * 1000 - mono_ns()
                if attente > 0:
                    time.sleep(attente / 1e9)
                if ARRET.is_set():
                    return
                yield tr
            return
        a = socket.create_connection((HOTE, self.amont_port), timeout=5)
        a.settimeout(0.5)
        tr = Tramage()
        t0 = mono_ns()
        while not ARRET.is_set():
            try:
                x = a.recv(65536)
            except socket.timeout:
                continue
            if not x:
                return
            for t in tr.pousser(x):
                if self.ecrire:
                    self.ecrire.write(((mono_ns() - t0) // 1000).to_bytes(8, 'big') + t)
                yield t

    def run(self):
        while not ARRET.is_set():
            try:
                c, _ = self.ls.accept()
            except socket.timeout:
                continue
            self.connexions += 1
            try:
                for t in self.source():
                    t_ns = mono_ns()
                    c.sendall(t)
                    R.noter('recepteur', t, t_ns)
                    self.ecrites += 1
            except OSError:
                pass
            finally:
                c.close()
                if self.ecrire:
                    self.ecrire.flush()


# ---- Faux caster NTRIP ---------------------------------------------------------------------------

class Caster(threading.Thread):
    """Sources NTRIP 1/2 ; clients GET (réponse NTRIP 1 `ICY 200 OK`, flux brut). lent_octets_s :
    lecture limitée de chaque source (caster lent), fenêtre TCP réduite."""

    def __init__(self, port, nom, lent_octets_s=0):
        super().__init__(daemon=True)
        self.nom = nom
        self.lent = lent_octets_s
        self.ls = ecouteur(port, rcvbuf=4096 if lent_octets_s else None)
        self.v = threading.Lock()
        self.clients = {}
        self.sources = {}

    def run(self):
        while not ARRET.is_set():
            try:
                c, _ = self.ls.accept()
            except socket.timeout:
                continue
            threading.Thread(target=self.servir, args=(c,), daemon=True).start()

    def servir(self, c):
        try:
            c.settimeout(30)
            h = b''
            while b'\r\n\r\n' not in h and len(h) < 8192:
                x = c.recv(1 if self.lent else 4096)
                if not x:
                    return
                h += x
            tete, _, reste = h.partition(b'\r\n\r\n')
            l1 = tete.split(b'\r\n')[0].decode('latin-1').split()
            if len(l1) >= 3 and l1[0] == 'SOURCE':
                self.source(c, l1[2].lstrip('/'), False, reste)
            elif len(l1) >= 2 and l1[0] == 'POST':
                self.source(c, l1[1].lstrip('/'), True, reste)
            elif len(l1) >= 2 and l1[0] == 'GET':
                m = l1[1].lstrip('/')
                c.sendall(b'ICY 200 OK\r\n\r\n')
                with self.v:
                    self.clients.setdefault(m, []).append(c)
                c = None
            else:
                c.sendall(b'HTTP/1.1 400 Bad Request\r\n\r\n')
        except OSError:
            pass
        finally:
            if c is not None:
                c.close()

    def source(self, c, m, v2, reste):
        c.sendall(b'HTTP/1.1 200 OK\r\n\r\n' if v2 else b'ICY 200 OK\r\n')
        with self.v:
            self.sources[m] = self.sources.get(m, 0) + 1
        point = f'caster:{m}'
        tr = Tramage()
        x = reste
        t_noyau = None
        c.settimeout(1)
        if self.lent:
            datation_noyau(c)
        while not ARRET.is_set():
            if x:
                t_ns = mono_ns()
                for t in tr.pousser(x):
                    R.noter(point, t, t_ns)
                    if t_noyau is not None:
                        R.noter(point + '@noyau', t, t_noyau)
                    self.relayer(m, t)
                if tr.crc_faux:
                    R.crc_faux(point, tr.crc_faux)
                    tr.crc_faux = 0
            if self.lent:
                time.sleep(0.25)
                n = max(1, self.lent // 4)
            else:
                n = 65536
            try:
                if self.lent:
                    x, t_noyau = recv_date(c, n)
                else:
                    x = c.recv(n)
            except socket.timeout:
                x = b''
                continue
            except OSError:
                return
            if not x:
                return

    def relayer(self, m, t):
        with self.v:
            cl = list(self.clients.get(m, []))
        for k in cl:
            try:
                k.sendall(t)
            except OSError:
                with self.v:
                    if k in self.clients.get(m, []):
                        self.clients[m].remove(k)


# ---- Clients (rover du caster, client du serveur TCP local) ------------------------------------

class Client(threading.Thread):
    def __init__(self, point, port, requete=None, lent_octets_s=0):
        super().__init__(daemon=True)
        self.point, self.port, self.req, self.lent = point, port, requete, lent_octets_s

    def run(self):
        while not ARRET.is_set():
            try:
                s = socket.socket()
                if self.lent:
                    s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
                    datation_noyau(s)
                s.settimeout(2)
                s.connect((HOTE, self.port))
                if self.req:
                    s.sendall(self.req)
                    h = b''
                    while b'\r\n\r\n' not in h:
                        x = s.recv(1)
                        if not x:
                            raise OSError('fin')
                        h += x
                tr = Tramage()
                s.settimeout(1)
                while not ARRET.is_set():
                    t_noyau = None
                    try:
                        if self.lent:
                            x, t_noyau = recv_date(s, max(1, self.lent // 4))
                        else:
                            x = s.recv(65536)
                    except socket.timeout:
                        continue
                    if not x:
                        break
                    t_ns = mono_ns()
                    for t in tr.pousser(x):
                        R.noter(self.point, t, t_ns)
                        if t_noyau is not None:
                            R.noter(self.point + '@noyau', t, t_noyau)
                    if tr.crc_faux:
                        R.crc_faux(self.point, tr.crc_faux)
                        tr.crc_faux = 0
                    if self.lent:
                        time.sleep(0.25)
                s.close()
            except OSError:
                time.sleep(0.5)


# ---- Station -----------------------------------------------------------------------------------

def config_station(d, ports, scenario):
    os.makedirs(os.path.join(d, 'secrets'), mode=0o700, exist_ok=True)
    for f in ('s1', 's2', 's3', 's4'):
        p = os.path.join(d, 'secrets', f)
        with open(p, 'w') as x:
            x.write(f'essai-{secrets.token_hex(8)}\n')
        os.chmod(p, 0o600)
    sorties = [
        ('ESSAI1', ports['caster'], 2, ''),
        ('ESSAI2', ports['caster'], 1, ''),
        # Troisième destination : messages choisis par liste de numéros (sans 1005), comme une
        # destination qui n'attend que les observations et les éphémérides.
        ('ESSAI3', ports['caster'], 2, 'keep_types = [1077, 1087, 1097, 1127, 1019, 1020, 1045, 1046]\n'),
    ]
    if scenario == 'lent':
        sorties = [
            ('ESSAI1', ports['caster'], 2, ''),
            ('LENT', ports['caster_lent'], 2, ''),
            ('ABSENT', ports['ferme'], 2, ''),
        ]
    t = ['# Écrit par parcours_minimal.py (banc sur 127.0.0.1, mots de passe factices).',
         'version = 1', '', '[station]', 'name = "ESSAI"', '', '[api]', f'listen = "{HOTE}:{ports["api"]}"', '',
         '[[pipeline]]', 'id = "base"', '', '[[pipeline.input]]', 'kind = "tcp"',
         f'address = "{HOTE}:{ports["relais"]}"', '', '[pipeline.station]', 'station_id = 0',
         'llh = [45.123456700, 5.765432100, 312.4000]', 'antenna = "ADVNULLANTENNA"', '']
    for i, (m, port, v, extra) in enumerate(sorties, 1):
        t += ['[[pipeline.output]]', 'kind = "ntrip"', f'host = "{HOTE}"', f'port = {port}',
              f'mountpoint = "{m}"', f'version = {v}', f'password_file = "secrets/s{i}"']
        if extra:
            t.append(extra.rstrip())
        t.append('')
    t += ['[[pipeline.output]]', 'kind = "tcp_server"', f'listen = "{HOTE}:{ports["tcp"]}"', '']
    p = os.path.join(d, 'station.toml')
    with open(p, 'w') as f:
        f.write('\n'.join(t))
    os.chmod(p, 0o600)
    return p


def api(port, chemin, corps=None, cookie=None, timeout=5):
    req = urllib.request.Request(f'http://{HOTE}:{port}{chemin}',
                                 data=json.dumps(corps).encode() if corps is not None else None,
                                 headers={'content-type': 'application/json'} if corps is not None else {})
    if cookie:
        req.add_header('cookie', cookie)
    if corps is not None:
        req.add_header('origin', f'http://{HOTE}:{port}')
    t0 = mono_ns()
    with urllib.request.urlopen(req, timeout=timeout) as r:
        b = r.read()
        return json.loads(b) if b else None, (mono_ns() - t0) / 1e6, r.headers


class Sondes(threading.Thread):
    """Chaque seconde : CPU (utime+stime), mémoire (VmRSS, VmHWM), descripteurs, fils du processus
    de la Station ; durée de GET /api/status et fraîcheur de chaque sortie (`freshness`)."""

    def __init__(self, pid, port):
        super().__init__(daemon=True)
        self.pid, self.port = pid, port
        self.echantillons = []
        self.appels_ms = []
        self.appels_echecs = 0
        self.fraicheur = {}  # libellé de sortie -> [(t_s, état, freshness ou None)]

    def lire(self):
        with open(f'/proc/{self.pid}/stat') as f:
            champs = f.read().rsplit(')', 1)[1].split()
        ticks = int(champs[11]) + int(champs[12])
        m = {}
        with open(f'/proc/{self.pid}/status') as f:
            for ligne in f:
                k, _, v = ligne.partition(':')
                if k in ('VmRSS', 'VmHWM', 'Threads'):
                    m[k] = int(v.split()[0])
        fds = len(os.listdir(f'/proc/{self.pid}/fd'))
        return ticks, m, fds

    def run(self):
        avant = None
        while not ARRET.is_set():
            t = mono_ns()
            try:
                ticks, m, fds = self.lire()
            except OSError:
                return
            if avant:
                cpu = (ticks - avant[0]) / CLK_TCK / ((t - avant[1]) / 1e9) * 100
                self.echantillons.append({'t_s': round((t - DEBUT) / 1e9, 1), 'cpu_pct': round(cpu, 2),
                                          'rss_kib': m.get('VmRSS'), 'hwm_kib': m.get('VmHWM'),
                                          'fils': m.get('Threads'), 'fd': fds})
            avant = (ticks, t)
            try:
                v, ms, _ = api(self.port, '/api/status')
                self.appels_ms.append(ms)
                t_s = round((mono_ns() - DEBUT) / 1e9, 1)
                for p in (v or {}).get('pipelines', []):
                    for x in p.get('outputs', []):
                        self.fraicheur.setdefault(x.get('label'), []).append((t_s, x.get('state'), x.get('freshness')))
            except (OSError, ValueError):
                self.appels_echecs += 1
            ARRET.wait(max(0.0, 1.0 - (mono_ns() - t) / 1e9))


DEBUT = mono_ns()
# Marge d'ordonnancement sur l'âge des données gardées par la Station : une trame est écartée 1 ms
# après l'âge maximal, au réveil de la boucle d'événements (machine chargée comprise).
MARGE_MS = 500
# Lecteur lent : l'âge d'une trame à son arrivée dans le noyau du lecteur (datée par SO_TIMESTAMPNS)
# ne dépend que de la Station et du réseau : il doit rester ≤ âge maximal + MARGE_MS. Le temps passé
# ensuite dans le tampon de réception du lecteur (fenêtre réduite, lu à 64 o/s) ne dépend que de lui :
# l'âge à la lecture doit seulement rester borné, par âge maximal + taille réelle de ce tampon
# (SO_RCVBUF relu) / débit de lecture.
LECTEUR_OCTETS_S = 64


def centiles(v):
    if not v:
        return None
    s = sorted(v)

    def q(p):
        return s[min(len(s) - 1, max(0, int(round(p / 100 * len(s) + 0.5)) - 1))]
    return {'n': len(s), 'p50': round(q(50), 2), 'p95': round(q(95), 2), 'p99': round(q(99), 2),
            'max': round(s[-1], 2), 'moyenne': round(statistics.fmean(s), 2)}


def apparier(envoyees, recues, fenetre):
    """envoyees : [(clé, t, trame)] du récepteur dans la fenêtre. recues : passages d'un point.
    Rend retards (ms), manquantes, hors d'ordre, octets différents, âge des dernières."""
    pos = {}
    for (k, ty, t, tr) in recues:
        if k is not None and k not in pos:
            pos[k] = (t, tr)
    retards, manquantes, differentes = [], 0, 0
    dernier_t, hors_ordre = -1, 0
    for k, t_env, tr in envoyees:
        x = pos.get(k)
        if not x:
            manquantes += 1
            continue
        retards.append((x[0] - t_env) / 1e6)
        if x[1] != tr:
            differentes += 1
        if x[0] < dernier_t:
            hors_ordre += 1
        dernier_t = x[0]
    return retards, manquantes, hors_ordre, differentes


def age_des_recues(recues, env_t, debut_ns, fin_ns):
    """Pour chaque trame MSM reçue dans [debut, fin] : âge = arrivée − envoi par le récepteur."""
    out = []
    for (k, ty, t, tr) in recues:
        if k is None or not (debut_ns <= t <= fin_ns):
            continue
        e = env_t.get(k)
        if e is not None:
            out.append(((t - DEBUT) / 1e9, (t - e) / 1e6))
    return out


def verifier_types(port, echec):
    """Les compteurs de la Station ne sont pas un accusé de réception du caster.
    Sur cette boucle locale, encadrer le relevé par deux lectures indépendantes du caster."""
    with R.v:
        avant = {k: dict(v) for k, v in R.types.items()}
    vue, _, _ = api(port, '/api/vigie/rtcm')
    if not vue.get('known') or not vue.get('since_ms') or len(vue['outputs']) != 3:
        echec('relevé RTCM des trois sorties indisponible')
        return
    for i, sortie in enumerate(vue['outputs']):
        nom = f'ESSAI{i + 1}'
        point = 'caster:' + nom
        if (sortie['chain'], sortie['index'], sortie['mountpoint']) != ('base', i, nom):
            echec(f'{nom} : mauvaise destination du relevé RTCM')
        par_type = {x['type']: x for x in sortie['types']}
        if not par_type[1005]['produced'] or not par_type[1077]['sent']:
            echec(f'{nom} : production de 1005 ou écriture de 1077 manquante')
        if nom == 'ESSAI3':
            for t in (1005, 1006, 1033):
                x = par_type[t]
                if x['state'] != 'excluded' or x['reason'] != 'keep' or x['sent'] or x['last_ms'] is not None:
                    echec(f'{nom} : {t} non exclue par la sélection de la sortie')
        elif not par_type[1005]['sent'] or not par_type[1005]['last_ms']:
            echec(f'{nom} : dernière transmission de 1005 absente')
        # Position de la base : le relevé dit si elle part sur cette sortie, et sinon pourquoi.
        pos = sortie.get('base_position') or {}
        if nom == 'ESSAI3':
            if pos.get('sent') is not False or pos.get('reason') != 'output_filter' or pos.get('type') != 1005:
                echec(f'{nom} : position de la base non signalée absente, ou sans sa raison ({pos})')
        elif pos.get('sent') is not True or pos.get('reason') is not None or pos.get('type') != 1005 \
                or not pos.get('last_ms'):
            echec(f'{nom} : position de la base non signalée envoyée ({pos})')
        # Le noyau et le lecteur peuvent encore avoir des octets en attente.
        fin = time.monotonic() + 2
        while True:
            with R.v:
                apres = dict(R.types.get(point, {}))
            if all(x['sent'] <= apres.get(t, 0) for t, x in par_type.items()) or time.monotonic() >= fin:
                break
            time.sleep(0.01)
        for t in set(avant.get(point, {})) | set(par_type):
            if t not in par_type or not avant.get(point, {}).get(t, 0) <= par_type[t]['sent'] <= apres.get(t, 0):
                echec(f'{nom} : compteur {t} incompatible avec les réceptions du caster')
    # /api/status ne porte `base_position` que sur la sortie dont un réglage retire la position.
    etat, _, _ = api(port, '/api/status')
    vus = {x.get('label'): x.get('base_position') for p in etat['pipelines'] for x in p['outputs']}
    marquees = sorted(k for k, v in vus.items() if v is not None)
    if len(marquees) != 1 or 'ESSAI3' not in marquees[0] or vus[marquees[0]].get('reason') != 'output_filter' \
            or vus[marquees[0]].get('sent') is not False:
        echec(f'/api/status : position de la base absente attendue sur ESSAI3 seulement ({marquees})')
    return vue


def principal():
    a = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    a.add_argument('--station', required=True)
    a.add_argument('--faux-recepteur')
    a.add_argument('--scenario', choices=('s1', 'lent'), default='s1')
    a.add_argument('--duree', type=float, default=120)
    a.add_argument('--chauffe', type=float, default=15)
    a.add_argument('--dossier')
    a.add_argument('--port-base', type=int, default=25500)
    a.add_argument('--graine', type=int, default=41)
    a.add_argument('--capture', help='rejouer cette capture figée au lieu du faux récepteur')
    a.add_argument('--ecrire-capture', help='écrire la capture du flux du faux récepteur')
    a.add_argument('--resultat')
    a.add_argument('--valgrind', action='store_true', help='Station sous valgrind (fuites, erreurs)')
    a.add_argument('--age-max', type=int, help='âge maximal des données des sorties réseau (s, vigie.json)')
    o = a.parse_args()
    if not o.capture and not o.faux_recepteur:
        a.error('--faux-recepteur ou --capture')
    o.station = os.path.abspath(o.station)
    o.faux_recepteur = o.faux_recepteur and os.path.abspath(o.faux_recepteur)
    o.capture = o.capture and os.path.abspath(o.capture)
    b = o.port_base
    ports = {'recepteur': b, 'relais': b + 1, 'caster': b + 10, 'caster_lent': b + 11, 'ferme': b + 12,
             'tcp': b + 16, 'api': b + 80}
    d = o.dossier or tempfile.mkdtemp(prefix='parcours-')
    os.makedirs(d, exist_ok=True)
    procs = []
    resultat = {'scenario': o.scenario, 'duree_s': o.duree, 'chauffe_s': o.chauffe, 'ports': ports,
                'entree': 'capture ' + os.path.basename(o.capture) if o.capture else f'faux_recepteur rtcm graine {o.graine}'}
    echecs = []

    def echec(m):
        echecs.append(m)
        print('ÉCHEC :', m)

    try:
        if not o.capture:
            procs.append(subprocess.Popen([o.faux_recepteur, 'rtcm', str(o.graine), str(ports['recepteur'])],
                                          stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                          stderr=open(os.path.join(d, 'faux-recepteur.log'), 'w')))
            time.sleep(0.5)
        Relais(ports['relais'], ports['recepteur'], o.capture, o.ecrire_capture).start()
        Caster(ports['caster'], 'caster').start()
        if o.scenario == 'lent':
            Caster(ports['caster_lent'], 'caster lent', lent_octets_s=64).start()
        cfg = config_station(d, ports, o.scenario)
        if o.age_max:
            with open(os.path.join(d, 'vigie.json'), 'w') as f:
                json.dump({'age_max_s': o.age_max}, f)
        env = dict(os.environ, STATION_CONFIG=cfg)
        cmd = [o.station]
        if o.valgrind:
            cmd = ['valgrind', '--error-exitcode=99', '--leak-check=full', f'--log-file={d}/valgrind.log'] + cmd
        st = subprocess.Popen(cmd, env=env, cwd=d, stdin=subprocess.DEVNULL, stdout=open(os.path.join(d, 'station.log'), 'w'),
                              stderr=subprocess.STDOUT)
        procs.append(st)
        t_lance = mono_ns()
        prete = None
        while mono_ns() - t_lance < 30e9:
            try:
                api(ports['api'], '/api/status', timeout=1)
                prete = (mono_ns() - t_lance) / 1e6
                break
            except (OSError, ValueError):
                time.sleep(0.05)
        if prete is None:
            echec('la Station ne répond pas sur /api/status en 30 s')
            return finir(resultat, echecs, o, d, procs)
        resultat['station_prete_ms'] = round(prete, 1)
        Client('rover:ESSAI1', ports['caster'], b'GET /ESSAI1 HTTP/1.0\r\nUser-Agent: NTRIP essai\r\n\r\n').start()
        Client('tcp_local', ports['tcp']).start()
        if o.scenario == 'lent':
            Client('tcp_local_lent', ports['tcp'], lent_octets_s=64).start()
        sondes = Sondes(st.pid, ports['api'])
        sondes.start()
        # Première observation utilisable au caster (depuis le lancement du processus).
        premiere = None
        while mono_ns() - t_lance < o.duree * 1e9:
            if premiere is None:
                with R.v:
                    p = R.points.get('caster:ESSAI1', [])
                    if any(est_msm(x[1]) for x in p):
                        premiere = (next(x[2] for x in p if est_msm(x[1])) - t_lance) / 1e6
            if st.poll() is not None:
                echec(f'la Station s\'est arrêtée (code {st.returncode})')
                break
            time.sleep(0.2)
        resultat['premiere_observation_caster_ms'] = round(premiere, 1) if premiere else None
        if o.scenario == 's1' and not o.capture:
            resultat['rtcm'] = verifier_types(ports['api'], echec)
        statut, _, _ = api(ports['api'], '/api/status')
        resultat['statut'] = {'version': statut.get('version'), 'edition': statut.get('edition'),
                              'sante': statut.get('health'), 'raison': statut.get('health_reason'),
                              'chaines': [{'id': p['id'], 'position_declaree': p.get('position_declared'),
                                           'position_source': (p.get('obs') or {}).get('position_source'),
                                           'entrees': [{k: i.get(k) for k in ('label', 'state', 'frames', 'crc_errors')}
                                                       for i in p.get('inputs', [])],
                                           'sorties': [{k: s.get(k) for k in ('label', 'state', 'frames_sent', 'bytes_sent',
                                                                              'lagged_frames', 'sessions', 'last_error',
                                                                              'clients')}
                                                       for s in p.get('outputs', [])]}
                                          for p in statut.get('pipelines', [])]}
        # Position déclarée : vue sans session, puis avec une session (mot de passe factice créé ici).
        pos, _, _ = api(ports['api'], '/api/position')
        vue = {'sans_session': [{k: p.get(k) for k in ('declared', 'llh', 'ecef')} for p in pos.get('pipelines', [])]}
        try:
            # Les destinations ont déjà un mot de passe : le premier de la page demande d'en retaper un.
            with open(os.path.join(d, 'secrets', 's1')) as f:
                preuve = f.read().strip()
            _, _, h = api(ports['api'], '/api/login/setup', {'password': secrets.token_urlsafe(18), 'proof': preuve})
            ck = (h.get('set-cookie') or '').split(';')[0]
            pos2, _, _ = api(ports['api'], '/api/position', cookie=ck)
            vue['avec_session'] = [{k: p.get(k) for k in ('declared', 'llh', 'ecef')} for p in pos2.get('pipelines', [])]
        except (OSError, ValueError) as e:
            vue['avec_session'] = f'session non ouverte : {e}'
        resultat['position_api'] = vue
        ARRET.set()
        time.sleep(1.2)
        fin_ns = mono_ns()
        # ---- Analyse ----
        with R.v:
            points = {k: list(v) for k, v in R.points.items()}
            types = {k: dict(sorted(v.items())) for k, v in R.types.items()}
            crc = dict(R.crc)
        rec = points.get('recepteur', [])
        debut_f = t_lance + o.chauffe * 1e9
        fin_f = fin_ns - 4e9  # dernières secondes : encore en route
        envoyees = [(k, t, tr) for (k, ty, t, tr) in rec if k is not None and debut_f <= t <= fin_f]
        env_t = {k: t for (k, ty, t, tr) in rec if k is not None}
        resultat['recepteur'] = {'trames': len(rec), 'msm_dans_fenetre': len(envoyees), 'types': types.get('recepteur')}
        attendus = ['caster:ESSAI1', 'rover:ESSAI1', 'tcp_local']
        attendus += ['caster:ESSAI2', 'caster:ESSAI3'] if o.scenario == 's1' else []
        lents = ['caster:LENT', 'tcp_local_lent'] if o.scenario == 'lent' else []
        resultat['points'] = {}
        for p in attendus + lents:
            ret, manq, ordre, diff = apparier(envoyees, points.get(p, []), None)
            r = {'trames': len(points.get(p, [])), 'types': types.get(p), 'crc_faux': crc.get(p, 0),
                 'msm_manquantes': manq, 'hors_ordre': ordre, 'octets_differents': diff,
                 'retard_ms': centiles(ret)}
            if p in lents:
                ages = age_des_recues(points.get(p, []), env_t, t_lance, fin_ns)
                r['age_ms_par_minute'] = {}
                for t_s, age in ages:
                    m = str(int(t_s // 60))
                    r['age_ms_par_minute'][m] = max(r['age_ms_par_minute'].get(m, 0), round(age, 1))
                r['age_derniere_ms'] = round(ages[-1][1], 1) if ages else None
                # même calcul à l'arrivée dans le noyau du lecteur (avant son propre tampon)
                ages_n = age_des_recues(points.get(p + '@noyau', []), env_t, t_lance, fin_ns)
                r['age_noyau_ms_par_minute'] = {}
                for t_s, age in ages_n:
                    m = str(int(t_s // 60))
                    r['age_noyau_ms_par_minute'][m] = max(r['age_noyau_ms_par_minute'].get(m, 0), round(age, 1))
            resultat['points'][p] = r
            if p in attendus:
                if not envoyees:
                    echec('aucune trame MSM envoyée par le récepteur dans la fenêtre')
                elif manq or ordre or diff or crc.get(p, 0):
                    echec(f'{p} : {manq} manquantes, {ordre} hors d\'ordre, {diff} différentes, {crc.get(p, 0)} CRC faux')
        for p in ('caster:ESSAI1', 'caster:ESSAI2'):
            if o.scenario == 's1' and not (types.get(p) or {}).get(1005):
                echec(f'{p} : aucune 1005 (position déclarée) reçue')
        if o.scenario == 's1' and any(t in types.get('caster:ESSAI3', {}) for t in (1005, 1006, 1033)):
            echec('ESSAI3 : message exclu reçu par le caster')
        resultat['ressources'] = {
            'cpu_pct': centiles([e['cpu_pct'] for e in sondes.echantillons if e['t_s'] * 1e9 >= o.chauffe * 1e9]),
            'rss_kib_debut_fin_max': [sondes.echantillons[0]['rss_kib'], sondes.echantillons[-1]['rss_kib'],
                                      max(e['rss_kib'] for e in sondes.echantillons)] if sondes.echantillons else None,
            'fd_debut_fin': [sondes.echantillons[0]['fd'], sondes.echantillons[-1]['fd']] if sondes.echantillons else None,
            'fils': sondes.echantillons[-1]['fils'] if sondes.echantillons else None,
            'appel_api_status_ms': centiles(sondes.appels_ms), 'appels_echoues': sondes.appels_echecs,
            'echantillons': sondes.echantillons}
        if o.scenario == 'lent':
            verifier_fraicheur(resultat, sondes, ports, o, echec)
        dur = (fin_f - debut_f) / 1e9
        oct_c = sum(len(x[3]) for x in points.get('caster:ESSAI1', []) if x[3] and debut_f <= x[2] <= fin_f)
        resultat['debit_msm_caster_essai1_octets_s'] = round(oct_c / dur, 1) if dur > 0 else None
        if st.poll() is not None and not echecs:
            echec(f'la Station s\'est arrêtée (code {st.returncode})')
    except Exception as e:  # noqa: BLE001 - tout incident du banc est rendu comme échec, processus arrêtés
        echec(f'incident du banc : {type(e).__name__} : {e}')
    finally:
        ARRET.set()
    return finir(resultat, echecs, o, d, procs)


def verifier_fraicheur(resultat, sondes, ports, o, echec):
    """Scénario lent : âge des données gardées par la Station, état « en retard », isolement des
    sorties normales, âge chez les lecteurs lents (critères de l'en-tête)."""
    age_max_ms = (o.age_max or 10) * 1000
    lents = {f'ntrip v2 {HOTE}:{ports["caster_lent"]}/LENT': 'LENT', f'serveur tcp {HOTE}:{ports["tcp"]}': 'tcp_local'}
    normales = {f'ntrip v2 {HOTE}:{ports["caster"]}/ESSAI1': 'ESSAI1'}
    f = {}
    for lab, ech in sondes.fraicheur.items():
        fr = [x[2] for x in ech if x[2]]
        f[lab] = {'releves': len(ech), 'en_retard': sum(1 for x in fr if x.get('late')),
                  'age_attente_max_ms': max((x.get('pending_age_ms') or 0 for x in fr), default=0),
                  'trames_ecartees': max((x.get('stale_frames') or 0 for x in fr), default=0),
                  'coupures': max((x.get('late_cuts') or 0 for x in fr), default=0),
                  'age_max_ms': fr[-1].get('max_age_ms') if fr else None}
    resultat['fraicheur'] = {'age_max_ms': age_max_ms, 'marge_ms': MARGE_MS, 'sorties': f}
    for lab, nom in lents.items():
        x = f.get(lab)
        if not x:
            echec(f'{nom} : sortie absente de /api/status')
            continue
        if not x['en_retard']:
            echec(f'{nom} : état « en retard » jamais vu')
        if x['age_attente_max_ms'] > age_max_ms + MARGE_MS:
            echec(f'{nom} : données gardées {x["age_attente_max_ms"]} ms > âge maximal {age_max_ms} ms')
        if x['age_max_ms'] not in (None, age_max_ms):
            echec(f'{nom} : âge maximal annoncé {x["age_max_ms"]} ms, réglé {age_max_ms} ms')
    for lab, nom in normales.items():
        x = f.get(lab)
        if x and (x['en_retard'] or x['trames_ecartees'] or x['coupures']):
            echec(f'{nom} : sortie normale vue en retard ({x})')
    for p in ('caster:ESSAI1', 'rover:ESSAI1', 'tcp_local'):
        r = (resultat['points'].get(p) or {}).get('retard_ms') or {}
        if r.get('p99') is None or r['p99'] > 20:
            echec(f'{p} : retard p99 {r.get("p99")} ms > 20 ms pendant que des sorties sont lentes')
    t = socket.socket()
    t.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
    tampon = t.getsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF)
    t.close()
    borne = age_max_ms + tampon * 1000 // LECTEUR_OCTETS_S
    resultat['fraicheur']['lecteur_lent'] = {'tampon_octets': tampon, 'borne_lecture_ms': borne,
                                             'borne_noyau_ms': age_max_ms + MARGE_MS}
    for p in ('caster:LENT', 'tcp_local_lent'):
        r = resultat['points'].get(p) or {}
        pire = max((r.get('age_ms_par_minute') or {}).values(), default=None)
        pire_n = max((r.get('age_noyau_ms_par_minute') or {}).values(), default=None)
        r['age_max_ms'], r['age_noyau_max_ms'] = pire, pire_n
        if pire is None or pire_n is None:
            echec(f'{p} : aucune trame lue (ou non datée par le noyau)')
            continue
        if pire_n > age_max_ms + MARGE_MS:
            echec(f'{p} : âge à l\'arrivée chez le lecteur {pire_n} ms > {age_max_ms + MARGE_MS} ms')
        if pire > borne:
            echec(f'{p} : âge des trames lues {pire} ms > {borne} ms (tampon du lecteur compris)')


def finir(resultat, echecs, o, d, procs):
    for p in reversed(procs):
        if p.poll() is None:
            p.send_signal(signal.SIGTERM)
            try:
                p.wait(20)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()
    if o.valgrind:
        resultat['valgrind_code'] = procs[-1].returncode if procs else None
        if procs and procs[-1].returncode == 99:
            echecs.append('valgrind : erreurs ou fuites (voir valgrind.log)')
    resultat['echecs'] = echecs
    resultat['verdict'] = 'tout est bon' if not echecs else 'ÉCHEC'
    resultat['dossier'] = d
    texte = json.dumps(resultat, ensure_ascii=False, indent=1)
    if o.resultat:
        with open(o.resultat, 'w') as f:
            f.write(texte + '\n')
    court = {k: v for k, v in resultat.items() if k != 'ressources'}
    court['ressources'] = {k: v for k, v in (resultat.get('ressources') or {}).items() if k != 'echantillons'}
    print(json.dumps(court, ensure_ascii=False, indent=1))
    print('RÉSULTAT :', resultat['verdict'])
    if not o.dossier and not echecs:
        shutil.rmtree(d, ignore_errors=True)
    return 0 if not echecs else 1


if __name__ == '__main__':
    sys.exit(principal())

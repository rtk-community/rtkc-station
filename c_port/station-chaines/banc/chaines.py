"""Banc du moteur des chaînes (lot A, tranche 2) : l'exécutable Rust et l'exécutable C reçoivent,
l'un après l'autre, la même configuration et les mêmes pairs sur 127.0.0.1 (mêmes ports) :
faux récepteurs TCP, faux casters NTRIP (entrée v2 par blocs, ICY, refus), faux casters qui
reçoivent une source (v1, v2, refus), rovers du serveur TCP et du caster local (sourcetable, 401,
404, 400, flux v1 et v2), ports série simulés par des pty (entrée et sortie), fichiers rejoués.

Comparés : octets reçus par chaque pair (requêtes des sources, corps décodé, flux des rovers et de
la sortie série), réponses du caster local, état des chaînes dans `/api/status` (instants
masqués : clés en `_ms`, vue du ciel réduite à « vide ou non », latence), fichiers horaires et
RINEX écrits (dates des lignes de programme masquées), routes `/api/flux/*` (refus au texte près,
forme des réponses).
Écart voulu, propre au C, vérifié puis ramené au Rust : le nom du produit (« RTKC ») dans l'agent NTRIP,
l'en-tête Server et la table des sources du caster local (noms, NOMS).

Usage : python3 -I banc/chaines.py <rtkc-station Rust> <rtkc-station C> [préfixe C…]
Les jeux de données viennent de `station-chaines-oracle --jeux` (variable ST_JEUX, sinon
/tmp/essai-0/sc-jeux)."""
import gzip
import http.client
import importlib.util
import json
import os
import pty
import re
import shutil
import signal
import socket
import subprocess
import sys
import termios
import threading
import time
import tty

RUST, CBIN = sys.argv[1], sys.argv[2]
PREFIXE = sys.argv[3:]
RACINE = f'/tmp/essai-0/sc-banc-{os.getpid():07d}'
JEUX = os.environ.get('ST_JEUX', '/tmp/essai-0/sc-jeux')
COMPTE = {'comparaisons': 0, 'ecarts': 0}
LENT = 3.0 if PREFIXE else 1.0  # valgrind : attentes allongées
# Sous un lanceur (valgrind), tout le banc est ralenti du facteur LENT : attentes du banc, cadence des
# pairs (faux récepteurs, faux casters, ports série). L'horloge de chaque station lancée l'est du même
# facteur (libfaketime, vitesse 1/LENT, horloge monotone comprise), aux deux places : vue de la
# station, la scène se déroule comme sans lanceur. Les reprises des entrées (2 s, 4 s, 8 s…), des
# sources NTRIP et le silence d'une chaîne suivie (5 s) tombent donc au même moment par rapport aux
# relevés du banc ; sans cela, les nombres de connexions, de trames et la dernière erreur ne disaient
# que le temps passé avant le relevé (12 écarts sous valgrind à l'étape 8). Sans lanceur (LENT = 1),
# rien ne change : ni libfaketime ni autre cadence.
FAKETIME_LIB = next((f for f in ('/usr/lib/x86_64-linux-gnu/faketime/libfaketimeMT.so.1',
                                 '/usr/lib/aarch64-linux-gnu/faketime/libfaketimeMT.so.1')
                     if os.path.exists(f)), None)
if LENT != 1.0 and not FAKETIME_LIB:
    raise SystemExit('libfaketime absente (paquet faketime) : nécessaire au banc des chaînes sous un lanceur')


PORTS_RENDUS = set()


def port_libre():
    """Port libre sur 127.0.0.1, jamais rendu deux fois dans un même banc : le noyau peut redonner
    un port qu'il vient de rendre, et deux ports égaux font refuser la configuration d'une station
    (« port pris deux fois ») ou rendent vivant un port censé être mort (10/12/2026)."""
    while True:
        s = socket.socket()
        s.bind(('127.0.0.1', 0))
        p = s.getsockname()[1]
        s.close()
        if p not in PORTS_RENDUS:
            PORTS_RENDUS.add(p)
            return p


def charger_gel():
    """Juge du banc figé (c_port/tools/banc_gel.py) : sans BANC_GEL, rien ne change."""
    if 'banc_gel' not in sys.modules:
        s = importlib.util.spec_from_file_location(
            'banc_gel', os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../tools/banc_gel.py'))
        m = importlib.util.module_from_spec(s)
        sys.modules['banc_gel'] = m
        s.loader.exec_module(m)
    return sys.modules['banc_gel']


def comparer(nom, a, b):
    COMPTE['comparaisons'] += 1
    if a != b:
        COMPTE['ecarts'] += 1
        print(f'ÉCART {nom}\n  Rust : {str(a)[:3000]}\n  C    : {str(b)[:3000]}')


def essai_port_libre():
    """Deux tirages du noyau identiques ne donnent jamais deux fois le même port au banc."""
    vrai = socket.socket
    tirages = iter([5000, 5000, 5001])

    class Faux:
        def __init__(self, *a):
            self.p = next(tirages)

        def bind(self, a):
            pass

        def getsockname(self):
            return ('127.0.0.1', self.p)

        def close(self):
            pass
    socket.socket = Faux
    try:
        obtenus = [port_libre(), port_libre()]
    finally:
        socket.socket = vrai
        PORTS_RENDUS.difference_update({5000, 5001})
    comparer('port_libre : jamais deux fois le même port', [5000, 5001], obtenus)


def jeu(nom):
    data = open(os.path.join(JEUX, nom + '.bin'), 'rb').read()
    idx = [int(x) for x in open(os.path.join(JEUX, nom + '.idx')).read().split()]
    return [data[a:b] for a, b in zip(idx, idx[1:] + [len(data)])]


def ecouteur(port):
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(('127.0.0.1', port))
    s.listen(16)
    s.settimeout(0.2)
    return s


class Pair(threading.Thread):
    """Serveur sur un port : `servir(conn)` pour chaque connexion ; garde ce qu'il reçoit."""

    def __init__(self, port):
        super().__init__(daemon=True)
        self.port = port
        self.fin = threading.Event()
        self.go = threading.Event()
        self.recu = []
        self.connexions = 0
        self.sock = ecouteur(port)
        self.start()

    def run(self):
        while not self.fin.is_set():
            try:
                c, _ = self.sock.accept()
            except OSError:
                continue
            self.connexions += 1
            threading.Thread(target=self.servir_garde, args=(c,), daemon=True).start()
        self.sock.close()

    def servir_garde(self, c):
        try:
            self.servir(c)
        except OSError:
            pass
        finally:
            c.close()

    def lire_tout(self, c, duree):
        c.settimeout(0.1)
        fin = time.time() + duree
        b = b''
        while time.time() < fin and not self.fin.is_set():
            try:
                x = c.recv(65536)
            except socket.timeout:
                continue
            if not x:
                break
            b += x
        return b


class Recepteur(Pair):
    """Faux récepteur TCP : envoie le jeu époque par époque après `go`, puis se tait ou ferme."""

    def __init__(self, port, epoques, fermer=False):
        self.epoques, self.fermer = epoques, fermer
        super().__init__(port)

    def servir(self, c):
        self.go.wait(30)
        for e in self.epoques:
            for k in range(0, len(e), 700):
                c.sendall(e[k:k + 700])
                time.sleep(0.01 * LENT)
            time.sleep(0.25 * LENT)
        if not self.fermer:
            self.fin.wait(60)


def dechunk(b):
    out, i = b'', 0
    while i < len(b):
        j = b.find(b'\r\n', i)
        if j < 0:
            return out + b'<reste:' + b[i:] + b'>'
        n = int(b[i:j].split(b';')[0], 16)
        if n == 0:
            break
        out += b[j + 2:j + 2 + n]
        i = j + 2 + n + 2
    return out


class CasterEntree(Pair):
    """Faux caster pour une entrée NTRIP : réponse selon `mode`, puis le jeu."""

    def __init__(self, port, mode, epoques=()):
        self.mode, self.epoques, self.requetes = mode, epoques, []
        super().__init__(port)

    def servir(self, c):
        c.settimeout(5 * LENT)
        h = b''
        while b'\r\n\r\n' not in h:
            x = c.recv(4096)
            if not x:
                return
            h += x
        self.requetes.append(h)
        m = self.mode
        if m == '401':
            c.sendall(b'HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\n\r\n')
            return
        if m == 'table':
            c.sendall(b'SOURCETABLE 200 OK\r\nContent-Length: 15\r\n\r\nENDSOURCETABLE\r\n')
            return
        if m == 'bizarre':
            c.sendall(b'RTSP/1.0 500 Ouille\r\n\r\n')
            return
        if m == 'icy':
            c.sendall(b'ICY 200 OK\r\n\r\n')
        else:
            c.sendall(b'HTTP/1.1 200 OK\r\nNtrip-Version: Ntrip/2.0\r\nTransfer-Encoding: chunked\r\n\r\n')
        self.go.wait(30)
        for e in self.epoques:
            for k in range(0, len(e), 900):
                part = e[k:k + 900]
                c.sendall(part if m == 'icy' else b'%x\r\n' % len(part) + part + b'\r\n')
                time.sleep(0.01 * LENT)
            time.sleep(0.25 * LENT)
        if m == 'fin':
            c.sendall(b'0\r\n\r\n')
            return
        self.fin.wait(60)


class CasterSource(Pair):
    """Faux caster qui reçoit une source : en-tête gardé, réponse selon `mode`, corps lu."""

    def __init__(self, port, mode):
        self.mode, self.tetes, self.corps = mode, [], b''
        super().__init__(port)

    def servir(self, c):
        c.settimeout(5 * LENT)
        h = b''
        while b'\r\n\r\n' not in h:
            x = c.recv(4096)
            if not x:
                return
            h += x
        tete, _, reste = h.partition(b'\r\n\r\n')
        self.tetes.append(tete)
        rep = {'ok2': b'HTTP/1.1 200 OK\r\n\r\n', 'icy': b'ICY 200 OK\r\n', '409': b'HTTP/1.1 409 Conflict\r\n\r\n',
               '401': b'HTTP/1.1 401 Unauthorized\r\n\r\n', 'bad': b'ERROR - Bad Password\r\n'}[self.mode]
        c.sendall(rep)
        if self.mode not in ('ok2', 'icy'):
            return
        b = reste + self.lire_tout(c, 6 * LENT)
        self.corps += b


def rover(port, requete, duree):
    """Client du serveur TCP (requete None) ou du caster local : octets reçus."""
    try:
        s = socket.create_connection(('127.0.0.1', port), timeout=5)
    except OSError as e:
        return f'connexion : {e.errno}'.encode()
    if requete:
        s.sendall(requete)
    s.settimeout(0.1)
    b, fin = b'', time.time() + duree
    while time.time() < fin:
        try:
            x = s.recv(65536)
        except socket.timeout:
            continue
        except OSError:
            break
        if not x:
            break
        b += x
    s.close()
    return b


def lancer(binaire, dossier, port, prefixe):
    log = open(os.path.join(dossier, 'station.log'), 'w')
    # Heure dite sûre : sinon la Station C garde ses trames en attente (st_rinex_run.h), selon la machine d'essai.
    env = dict(os.environ, RUST_LOG='warn', ST_HORLOGE_ETAT='synchro')
    if LENT != 1.0:
        env['LD_PRELOAD'] = ':'.join(x for x in (env.get('LD_PRELOAD'), FAKETIME_LIB) if x)
        env['FAKETIME'] = f'+0 x{1 / LENT:.6f}'
        env['FAKETIME_DONT_FAKE_MONOTONIC'] = '0'
    p = subprocess.Popen(prefixe + [binaire, '--config', os.path.join(dossier, 'station.toml')], env=env, stdout=log,
                         stderr=log, cwd=dossier)
    fin = time.time() + 60
    while time.time() < fin:
        try:
            socket.create_connection(('127.0.0.1', port), timeout=0.2).close()
            return p
        except OSError:
            time.sleep(0.1)
        if p.poll() is not None:
            break
    print(open(log.name, errors='replace').read()[-3000:])
    raise SystemExit(f'{binaire} ne répond pas sur {port} (code {p.poll()})')


def requete(port, chemin):
    c = http.client.HTTPConnection('127.0.0.1', port, timeout=30)
    try:
        c.request('GET', chemin, headers={'Host': f'127.0.0.1:{port}'})
        r = c.getresponse()
        return r.status, r.getheader('content-type'), r.read()
    finally:
        c.close()


def masquer(v, cle=None):
    if isinstance(v, dict):
        return {k: masquer(x, k) for k, x in v.items()}
    if isinstance(v, list):
        return [masquer(x, cle) for x in v]
    if cle and (cle.endswith('_ms') or cle == 'latency_ms') and v is not None:
        return '<ms>'
    return v


# Écart C voulu (README, lot A tranche 2, « Écarts voulus », durées des clôtures RINEX) : les
# sorties RINEX du C portent `closure` et `last_failure`, absents du Rust. Ils sont vérifiés
# (forme, durées ≥ 0, étapes ≤ total, issue), gardés dans CHAMPS_C pour être comparés à l'attendu
# du scénario, puis retirés : le reste de la sortie est comparé au Rust tel quel.
# Autre écart C voulu (fraîcheur des sorties réseau et série, destination trop lente) : les sorties
# ntrip, tcp_server, ntrip_caster et serial du C portent `freshness` seulement quand une destination
# est en retard, a vu des trames écartées pour âge ou a été coupée pour retard ; aucune destination de
# ce banc n'est lente, le champ ne doit donc jamais paraître ici (il ferait échouer la comparaison au
# Rust). Il est prouvé par `make essai-parcours-minimal PARCOURS_SCENARIO=lent`
# (station-paquet/banc/parcours_minimal.py) et, pour la sortie série, par `make essai-serie-age` (serie_age.py).
# Même essai pour un dernier écart C voulu : une sortie série du C compte dans `lagged_frames` les
# trames qui attendaient quand le port tombe en erreur (le Rust les perd sans les compter) ; aucun
# port de ce banc n'est bloqué avant de tomber.
# Autre écart C voulu (position de la base, constat A7) : une sortie ntrip du C porte `base_position`
# seulement quand un réglage (sélection de messages de la sortie, filtre de la chaîne) retire les
# messages 1005 et 1006 (ou celui des deux que la chaîne attend) ; aucune sortie de ce banc n'est
# réglée ainsi, le champ ne doit donc jamais paraître ici. Il est prouvé par
# `make essai-parcours-minimal` (sortie ESSAI3).
CHAMPS_C = []
ETAPES = ('reprise', 'snapshot', 'ecriture', 'publication', 'envoi', 'nettoyage')
ETAPES_ERREUR = ETAPES + ('occupee', 'tampon')
HEURE_S = re.compile(r'^\d{4}-\d\d-\d\dT\d\d:00:00Z$')
HEURE_MS = re.compile(r'^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3}Z$')


def forme_cloture(c):
    """Défauts de forme d'une clôture (`closure.last` ou `closure.last_recovery`)."""
    if c is None:
        return []
    d = []
    if not isinstance(c, dict) or set(c) != {'origin', 'period_start', 'started_at', 'duration_ms', 'phases_ms',
                                             'outcome', 'failed_phase'}:
        return [f'membres {c}']
    if c['origin'] not in ('rotation', 'end_of_stream', 'recovery'):
        d.append(f'origine {c["origin"]}')
    if not isinstance(c['period_start'], str) or not HEURE_S.match(c['period_start']):
        d.append(f'période {c["period_start"]}')
    if not isinstance(c['started_at'], str) or not HEURE_MS.match(c['started_at']):
        d.append(f'début {c["started_at"]}')
    tot, ph = c['duration_ms'], c['phases_ms']
    if type(tot) is not int or tot < 0:
        d.append(f'durée {tot}')
    elif not isinstance(ph, dict) or not set(ph) <= set(ETAPES) or \
            any(type(v) is not int or v < 0 for v in ph.values()) or sum(ph.values()) > tot + 1:
        d.append(f'étapes {ph} (total {tot})')
    if c['outcome'] == 'ok':
        if c['failed_phase'] is not None:
            d.append('étape en échec sur un succès')
    elif c['outcome'] != 'error' or c['failed_phase'] not in ETAPES_ERREUR:
        d.append(f'issue {c["outcome"]} {c["failed_phase"]}')
    return d


def champs_c(o):
    """Retire les champs propres au C d'une sortie ; rend (champs, défauts de forme)."""
    cl, lf = o.pop('closure', None), o.pop('last_failure', None)
    if cl is None and lf is None:
        return None, []
    d = []
    if cl is not None:
        if not isinstance(cl, dict) or set(cl) != {'count', 'failed', 'last', 'recoveries', 'failed_recoveries',
                                                   'last_recovery'}:
            d.append(f'closure {cl}')
        else:
            if any(type(cl[k]) is not int or cl[k] < 0 for k in ('count', 'failed', 'recoveries', 'failed_recoveries')) \
                    or cl['failed'] > cl['count'] or cl['failed_recoveries'] > cl['recoveries']:
                d.append(f'compteurs {cl}')
            if (cl['last'] is None) != (cl['count'] == 0) or (cl['last_recovery'] is None) != (cl['recoveries'] == 0):
                d.append('dernière clôture et compteurs')
            d += forme_cloture(cl['last']) + forme_cloture(cl['last_recovery'])
    if lf is not None:
        if not isinstance(lf, dict) or set(lf) != {'at', 'origin', 'phase', 'period_start', 'message'}:
            d.append(f'last_failure {lf}')
        elif not (isinstance(lf['at'], str) and HEURE_MS.match(lf['at'])
                  and lf['origin'] in ('rotation', 'end_of_stream', 'recovery', 'tick', 'stream')
                  and lf['phase'] in ETAPES_ERREUR and isinstance(lf['message'], str)
                  and lf['message'].startswith('RINEX : ')
                  and (lf['period_start'] is None or HEURE_S.match(lf['period_start']))):
            d.append(f'last_failure {lf}')
    return {'closure': cl, 'last_failure': lf}, d


def etat(port, chemins=None):
    _, _, b = requete(port, '/api/status')
    # Les pseudo-terminaux reçoivent un numéro qui dépend des autres terminaux ouverts sur la
    # machine : chaque chemin est remplacé par son rôle (entrée, sortie), ce qui vérifie encore
    # que chaque chaîne utilise le bon terminal.
    for role, chemin in sorted((chemins or {}).items(), key=lambda x: -len(x[1])):
        b = b.replace(chemin.encode(), f'<{role}>'.encode())
    v = json.loads(b)
    pipes = []
    for p in v.get('pipelines', []):
        p = dict(p)
        for k, o in enumerate(p.get('outputs', [])):
            c, defauts = champs_c(o)
            if c is not None or defauts:
                CHAMPS_C.append((port, p.get('id'), k, c, defauts))
        # Écart C voulu : une chaîne dont l'entrée principale est une autre chaîne porte
        # `derived: true` (Vigie y distingue un flux dérivé d'un récepteur) ; le Rust ne le donne que
        # dans les réglages. Le champ est gardé dans CHAMPS_C, comparé à l'attendu du scénario, puis
        # retiré ; toute autre valeur que true est un défaut de forme.
        if 'derived' in p:
            der = p.pop('derived')
            CHAMPS_C.append((port, p.get('id'), 'derived', der, [] if der is True else [f'derived {der!r}']))
        p['sky'] = bool(p.get('sky'))
        p.pop('autonomous_position', None)
        p.pop('sky_position', None)
        pipes.append(masquer(p))
    return pipes


DATE = re.compile(rb'\d{8} \d{6} (UTC|LCL)')

# Écart voulu : antenne d'un tampon RINEX, gardée à côté de lui par le C seul (c_port/include/station/st_rinex.h).
ANTENNE_C = re.compile(r'\.spool-\d+(-\d+)?\.meta$')


def fichiers(d):
    out = {}
    for racine, _, noms in os.walk(d):
        for n in sorted(noms):
            p = os.path.join(racine, n)
            rel = os.path.relpath(p, d)
            if rel in ('station.log', 'station.toml') or rel.startswith('secrets') or rel.endswith('.jsonl') \
                    or rel.startswith('journal') or rel.endswith('.json') or '/mode-transition' in '/' + rel \
                    or (ANTENNE_C.match(n) and n[:-4] + 'rtcm' in noms):
                continue
            b = open(p, 'rb').read()
            if n.endswith('.gz'):
                b = gzip.decompress(b)
            if n.endswith('.rtcm'):
                # tampon RINEX à l'arrêt : le Rust l'écrit à chaque tic (60 s), le C tout de suite
                b = 'tampon'
            else:
                b = DATE.sub(b'<date>', b)
                b = re.sub(rb'^.{20}PGM / RUN BY / DATE', b'<pgm>', b, flags=re.M)
            out[rel] = b
    return out


# Nom du produit (décision du propriétaire du 17/12/2026 : tout renommer, anciens noms acceptés en
# transition) : le programme unique C dit « RTKC » là où le Rust (oracle) dit « RTK Community », dans ces
# octets seulement : agent NTRIP des requêtes (User-Agent des entrées, Source-Agent des sources NTRIP 1),
# en-tête Server et table des sources
# du caster local. Seul endroit de ce banc où l'écart est admis : pour chaque clé, le Rust a exactement
# l'ancien texte (jamais le nouveau), le C exactement le nouveau (jamais l'ancien), autant de fois ; le
# Rust est alors récrit avec le texte du C (longueur annoncée Content-Length de la table des sources
# remise à jour), puis tout est comparé octet pour octet.
NOM_RUST, NOM_C = 'Station de RTK Community', 'RTKC Station'
NOMS = [(b'-Agent: NTRIP RtkcStation/0.1.0', b'-Agent: NTRIP RTKCStation/0.1.0'),  # User-Agent et Source-Agent
        (b'Server: RTK Community-Station/0.1.0', b'Server: RTKC-Station/0.1.0'),
        (b';GNSS;RTK Community;FRA;', b';GNSS;RTKC;FRA;'),
        (b';0;0;Station de RTK Community;none;', b';0;0;RTKC Station;none;'),
        # En-tête RINEX : organisme (« RUN BY » et « OBSERVER / AGENCY », champs de 20 et 40 caractères).
        # Les champs sont remplis à la largeur (20 et 40) depuis le nom : écrits ici avec le même nom
        # que la ligne du dessus (NOM_RUST), jamais en blancs comptés à la main, parce que la table de
        # marque de l'export change ce nom (« Station de RTK Community », coupé à 20 caractères dans
        # « RUN BY ») et que les blancs écrits n'auraient plus la bonne largeur.
        (f'{NOM_RUST[:20]:<20}'.encode() + b'<date> PGM / RUN BY / DATE', f'{NOM_C[:20]:<20}'.encode() + b'<date> PGM / RUN BY / DATE'),
        (f'{NOM_RUST[:40]:<40}'.encode() + b'OBSERVER / AGENCY', f'{NOM_C[:40]:<40}'.encode() + b'OBSERVER / AGENCY')]


def compter_o(v, t):
    if isinstance(v, (bytes, bytearray)):
        return bytes(v).count(t)
    if isinstance(v, str):
        return v.count(t.decode())
    if isinstance(v, (list, tuple)):
        return sum(compter_o(x, t) for x in v)
    if isinstance(v, dict):
        return sum(compter_o(x, t) for x in v.values())
    return 0


def remplacer_o(v, a, b):
    if isinstance(v, (bytes, bytearray)):
        v = bytes(v)
        tete, sep, corps = v.partition(b'\r\n\r\n')
        d = (len(b) - len(a)) * corps.count(a)
        if sep and d and b'ENDSOURCETABLE' in corps:
            tete = re.sub(rb'(?im)^(content-length: )(\d+)(?=\r?$)', lambda m: m.group(1) + str(int(m.group(2)) + d).encode(), tete)
        return tete.replace(a, b) + sep + corps.replace(a, b)
    if isinstance(v, str):
        return v.replace(a.decode(), b.decode())
    if isinstance(v, list):
        return [remplacer_o(x, a, b) for x in v]
    if isinstance(v, tuple):
        return tuple(remplacer_o(x, a, b) for x in v)
    if isinstance(v, dict):
        return {k: remplacer_o(x, a, b) for k, x in v.items()}
    return v


def noms(nom, r, c, cmp=None):
    """Rend r récrit avec les noms du C, après les contrôles (voir NOMS)."""
    cmp = cmp or comparer
    for vieux, neuf in NOMS:
        n = compter_o(r, vieux)
        if not n:
            continue
        cmp(f'{nom} [nom « {neuf.strip().decode()} » : Rust ancien, C nouveau, autant de fois]', (n, 0, n, 0),
            (n, compter_o(r, neuf), compter_o(c, neuf), compter_o(c, vieux)))
        r = remplacer_o(r, vieux, neuf)
    return r


def essai_noms():
    """L'outil de l'écart du nom : un vrai couple (table des sources, requête) ramené à l'égalité, longueur
    comprise ; contre-épreuves en écart : C avec l'ancien nom, C qui change autre chose, C dont la longueur
    annoncée est fausse, C sans l'agent."""
    def table(reseau, gen, n=None):
        corps = b'STR;BANC;base;RTCM 3.3;;2;GNSS;' + reseau + b';FRA;0.0;0.0;0;0;' + gen + b';none;B;N;0;\r\nENDSOURCETABLE\r\n'
        return (b'SOURCETABLE 200 OK\r\nServer: ' + (b'RTK Community-Station' if reseau == b'RTK Community' else b'RTKC-Station') +
                b'/0.1.0\r\nContent-Length: ' + str(len(corps) if n is None else n).encode() + b'\r\n\r\n' + corps)

    def req(agent):
        return [b'GET /M HTTP/1.1\r\nHost: 127.0.0.1\r\nUser-Agent: NTRIP ' + agent + b'/0.1.0\r\n\r\n']
    r = {'rover': table(b'RTK Community', b'Station de RTK Community'), 'req': req(b'RtkcStation')}
    c = {'rover': table(b'RTKC', b'RTKC Station'), 'req': req(b'RTKCStation')}

    def essai(cc):
        vus = []
        rr = noms('essai', r, cc, lambda _n, a, b: vus.append(a != b))
        return any(vus) or rr != cc
    with JUGE.auto_essai('noms'):
        comparer('essai noms : vrai couple ; ancien nom, autre chose, longueur fausse, sans agent',
                 (False, True, True, True, True),
                 (essai(c), essai(r), essai({**c, 'rover': c['rover'].replace(b'B;N;0', b'N;N;0')}),
                  essai({**c, 'rover': table(b'RTKC', b'RTKC Station', 999)}),
                  essai({**c, 'req': [b'GET /M HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n']})))


def dans_la_meme_heure(nom, les_deux, menage, fichiers_dates, horloge=time.time):
    """Joue les deux Stations (les_deux) et rend leur résultat. Les fichiers écrits portent l'heure
    UTC dans leur nom : si l'heure a changé entre le début de la première et la fin de la seconde, les
    deux sont rejouées en entier après ménage (une heure dure bien plus qu'un scénario). La
    comparaison qui suit reste la même : rien n'est toléré."""
    for _ in range(3):
        heure = int(horloge()) // 3600
        res = les_deux()
        if not fichiers_dates or int(horloge()) // 3600 == heure:
            return res
        print(f'{nom} : heure UTC changée pendant le scénario, rejoué en entier')
        menage()
    raise SystemExit(f'{nom} : heure UTC changée trois fois de suite pendant le scénario')


def essai_meme_heure():
    """Preuve du rejeu : à cheval sur l'heure, les deux passages sont refaits et tombent dans la même
    heure ; sans fichiers datés, ou dans la même heure, un seul passage ; jamais de boucle sans fin."""
    def cas(depart, duree, fichiers_dates):
        t, vus, menages = [depart], [], []

        def les_deux():
            deux = []
            for _ in range(2):
                deux.append(int(t[0]) // 3600)
                t[0] += duree
            vus.append(tuple(deux))
            return deux
        try:
            res = dans_la_meme_heure('essai', les_deux, lambda: menages.append(1), fichiers_dates, lambda: t[0])
        except SystemExit:
            res = 'abandon'
        return res, vus, len(menages)
    comparer('essai même heure : à cheval, rejoué une fois', ([1, 1], [(0, 1), (1, 1)], 1), cas(3599.0, 2.0, True))
    comparer('essai même heure : même heure, un passage', ([0, 0], [(0, 0)], 0), cas(100.0, 2.0, True))
    comparer('essai même heure : sans fichiers datés, un passage', ([0, 1], [(0, 1)], 0), cas(3599.0, 2.0, False))
    comparer('essai même heure : toujours à cheval, abandon', ('abandon', 3, 3),
             (lambda r: (r[0], len(r[1]), r[2]))(cas(3599.0, 3600.0, True)))


# Écart C voulu (st_route.h, st_router, 2) : quand aucune entrée n'était active, la première trame prise
# sur une autre chaîne part déjà avec l'identifiant de cette entrée ; le Rust l'envoie avec celui de la
# chaîne, puis change. Ici « suit » lit « serie » (identifiant 3 reçu, 0 diffusé). Le relevé du Rust est
# récrit pour cette seule trame, et pour le compte des trames récrites ; tout le reste est comparé tel quel.
PREMIERE_TRAME = {('fichier-serie', 'rover0'), ('fichier-serie', 'etat')}


def crc24q(b):
    c = 0
    for o in b:
        c ^= o << 16
        for _ in range(8):
            c = (c << 1) ^ (0x1864CFB if c & 0x800000 else 0)
    return c.to_bytes(3, 'big')


def premiere_trame(k, r):
    """Relevé du Rust `r` (point `k`) avec la première trame telle que le C doit l'envoyer. Un relevé qui
    n'a pas la forme connue est rendu tel quel : il fait alors un écart."""
    if k == 'etat':
        return [dict(p, rewritten=p['rewritten'] + 1) if p['id'] == 'suit' else p for p in r]
    n = 6 + ((r[1] & 3) << 8 | r[2]) if r and len(r) > 6 else 0
    if not n or r[:1] != b'\xd3' or (r[4] & 15, r[5]) != (0, 3) or r[n - 3:n] != crc24q(r[:n - 3]):
        return r
    t = r[:5] + b'\0' + r[6:n - 3]
    return t + crc24q(t) + r[n:]


class Scenario:
    """Une configuration et ses pairs, joués avec un exécutable."""

    def __init__(self, nom, toml, pairs, rovers=(), apres=None, attente=4.0, fichiers_dir=None, prepa=None):
        self.nom, self.toml, self.pairs, self.rovers, self.apres = nom, toml, pairs, rovers, apres
        self.attente, self.fichiers_dir, self.prepa = attente, fichiers_dir, prepa

    def jouer(self, binaire, prefixe, tag):
        d = os.path.join(RACINE, f'{self.nom}-{tag}')
        os.makedirs(os.path.join(d, 'secrets'), mode=0o700)
        with open(os.path.join(d, 'secrets/caster'), 'w') as f:
            f.write('motdepasse\n')
        os.chmod(os.path.join(d, 'secrets/caster'), 0o600)
        ports = self.ports
        pairs = [fab(ports) for fab in self.pairs]
        ctx = {'pairs': pairs, 'dir': d, 'ports': ports}
        if self.prepa:
            self.prepa(ctx)
        with open(os.path.join(d, 'station.toml'), 'w') as f:
            f.write(self.toml.format(**ports, **ctx.get('toml', {})))
        proc = lancer(binaire, d, ports['api'], prefixe)
        res = {}
        threads = []
        time.sleep(0.8 * LENT)
        for (k, (port_cle, req, duree)) in enumerate(self.rovers):
            t = threading.Thread(target=lambda k=k, p=port_cle, r=req, du=duree: res.__setitem__(
                f'rover{k}', rover(ports[p], r, du * LENT)), daemon=True)
            t.start()
            threads.append(t)
            time.sleep(0.15 * LENT)  # ordre des connexions fixé (plafond de clients)
        time.sleep(0.5 * LENT)
        for p in pairs:
            p.go.set()
        if 'go' in ctx:
            ctx['go']()
        time.sleep(self.attente * LENT)
        res['etat'] = etat(ports['api'], ctx.get('toml'))
        if self.apres:
            res.update(self.apres(ports, ctx))
        for t in threads:
            t.join(30)
        proc.send_signal(signal.SIGTERM)
        try:
            proc.wait(timeout=30)
        except subprocess.TimeoutExpired:
            proc.kill()
        for p in pairs:
            p.fin.set()
            p.join(5)
            if isinstance(p, CasterSource):
                res[f'source{p.port}'] = (p.tetes, p.corps if p.mode == 'icy' else dechunk(p.corps))
            if isinstance(p, CasterEntree):
                res[f'requetes{p.port}'] = p.requetes
        if 'fin' in ctx:
            res.update(ctx['fin']())
        if self.fichiers_dir:
            res['fichiers'] = fichiers(os.path.join(d, self.fichiers_dir))
        if getattr(self, 'taille_rinex', False):
            # Octets envoyés par la sortie RINEX = taille des fichiers compressés écrits : vérifié pour
            # chaque exécutable, puis masqué (la compression suit le contenu, dont l'organisme).
            taille = sum(os.path.getsize(os.path.join(r, n)) for r, _, ns in os.walk(os.path.join(d, self.fichiers_dir))
                         for n in ns if n.endswith('.gz'))
            for ch in res['etat']:
                for o in ch.get('outputs', []):
                    if o.get('kind') == 'rinex' and o.get('bytes_sent') == taille and taille > 0:
                        o['bytes_sent'] = '<taille des fichiers écrits>'
        return res

    def comparer(self):
        self.ports = {k: port_libre() for k in ('api', 'r1', 'r2', 'c1', 'c2', 's1', 's2', 's3', 'tcp', 'lc', 'occupe')}
        def les_deux():
            del CHAMPS_C[:]
            a = self.jouer(RUST, [], 'rust')
            champs_rust = CHAMPS_C[:]
            del CHAMPS_C[:]
            return a, champs_rust, self.jouer(CBIN, PREFIXE, 'c')

        def menage():
            for tag in ('rust', 'c'):
                shutil.rmtree(os.path.join(RACINE, f'{self.nom}-{tag}'))
        a, champs_rust, b = dans_la_meme_heure(self.nom, les_deux, menage, bool(self.fichiers_dir))
        with JUGE.fait_du_rust('champs propres au C absents du Rust'):
            comparer(f'{self.nom} : champs propres au C (absents du Rust)', champs_rust, [])
        champs = [(pipe, k, c) for (_, pipe, k, c, d) in CHAMPS_C]
        comparer(f'{self.nom} : champs propres au C, forme', [d for (_, _, _, _, d) in CHAMPS_C if d], [])
        attendu = self.champs_c(b) if hasattr(self, 'champs_c') else []
        comparer(f'{self.nom} : champs propres au C (écart voulu ; attendu, puis C)', attendu, champs)
        for k in sorted(set(a) | set(b)):
            # écart voulu des noms (NOMS ; au rejeu figé : jugé contre le relevé du Rust de la référence)
            p = f'{self.nom} : {k}'
            if (self.nom, k) in PREMIERE_TRAME:
                JUGE.ecart('première trame d\'une autre chaîne', lambda r, c, cmp, k=k, p=p:
                           (premiere_trame(k, noms(p, r, c, cmp)), c), p, a.get(k), b.get(k), comparer)
                continue
            JUGE.ecart('noms du produit', lambda r, c, cmp, p=p: (noms(p, r, c, cmp), c), p, a.get(k), b.get(k), comparer)


ENTETE = '''[station]
name = "Banc chaînes"

[api]
listen = "127.0.0.1:{api}"
'''

EPOQUES = jeu('rtcm') if os.path.exists(os.path.join(JEUX, 'rtcm.bin')) else []


def s_tcp():
    toml = ENTETE + '''
[[pipeline]]
id = "base"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{r1}"

[[pipeline.output]]
kind = "tcp_server"
listen = "127.0.0.1:{tcp}"
max_clients = 2

[[pipeline.output]]
kind = "ntrip_caster"
listen = "127.0.0.1:{lc}"
mountpoint = "BANC"
user = "rover"
password_file = "secrets/caster"
max_clients = 2

[[pipeline.output]]
kind = "ntrip"
host = "127.0.0.1"
port = {s1}
mountpoint = "SRC2"
password_file = "secrets/caster"

[[pipeline.output]]
kind = "ntrip"
host = "127.0.0.1"
port = {s2}
mountpoint = "SRC1"
version = 1
password_file = "secrets/caster"
drop_types = [1019]

[[pipeline.output]]
kind = "file"
dir = "archives"
keep_days = 3

[[pipeline.output]]
kind = "rinex"
dir = "rinex"
'''
    ok = b'Authorization: Basic cm92ZXI6bW90ZGVwYXNzZQ==\r\n'
    rovers = [
        ('tcp', None, 6), ('tcp', None, 6), ('tcp', None, 2),
        ('lc', b'GET /BANC HTTP/1.1\r\nNtrip-Version: Ntrip/2.0\r\n' + ok + b'\r\n', 6),
        ('lc', b'GET /BANC HTTP/1.0\r\n' + ok + b'\r\n', 6),
        ('lc', b'GET / HTTP/1.0\r\n\r\n', 2), ('lc', b'GET / HTTP/1.1\r\nNtrip-Version: Ntrip/2.0\r\n\r\n', 2),
        ('lc', b'GET /AUTRE HTTP/1.1\r\nNtrip-Version: Ntrip/2.0\r\n\r\n', 2), ('lc', b'GET /AUTRE HTTP/1.0\r\n\r\n', 2),
        ('lc', b'GET /BANC HTTP/1.1\r\nNtrip-Version: Ntrip/2.0\r\nAuthorization: Basic eDp5\r\n\r\n', 2),
        ('lc', b'POST /BANC HTTP/1.1\r\n\r\n', 2),
    ]

    def apres(ports, ctx):
        # troisième rover du caster local alors que deux sont servis : 503
        return {'plein': rover(ports['lc'], b'GET /BANC HTTP/1.0\r\n' + ok + b'\r\n', 1)}

    return Scenario('tcp-rtcm', toml,
                    [lambda p: Recepteur(p['r1'], EPOQUES), lambda p: CasterSource(p['s1'], 'ok2'),
                     lambda p: CasterSource(p['s2'], 'icy')],
                    rovers, apres, attente=3.5, fichiers_dir='.')


def s_rinex_reprise():
    """Tampons illisibles laissés par un arrêt dans deux heures passées : repris au démarrage et
    refusés par les deux Stations (même état, même erreur) ; le C montre en plus la clôture de
    reprise chronométrée et la dernière erreur (écart voulu, vérifié puis retiré)."""
    toml = ENTETE + '''
[[pipeline]]
id = "base"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{r1}"

[[pipeline.output]]
kind = "rinex"
dir = "rinex"
'''
    heure = int(time.time()) // 3600 * 3600
    debuts = [heure - 3 * 3600, heure - 2 * 3600]

    def prepa(ctx):
        for t in debuts:
            jour = time.strftime('%Y%m%d', time.gmtime(t))
            os.makedirs(os.path.join(ctx['dir'], 'rinex', jour), exist_ok=True)
            with open(os.path.join(ctx['dir'], 'rinex', jour, f'.spool-{t}.rtcm'), 'wb') as f:
                f.write(b'pas du RTCM')

    def attendu(res):
        sortie = res['etat'][0]['outputs'][0]
        cl = {'count': 0, 'failed': 0, 'last': None, 'recoveries': 2, 'failed_recoveries': 2, 'last_recovery': '<reprise>'}
        lf = {'at': '<heure>', 'origin': 'recovery', 'phase': 'ecriture', 'period_start': '<période>',
              'message': sortie.get('last_error')}
        return [('base', 0, {'closure': cl, 'last_failure': lf})]

    sc = Scenario('rinex-reprise', toml, [lambda p: Recepteur(p['r1'], EPOQUES)], [], attente=2.0, prepa=prepa)
    periode = time.strftime('%Y-%m-%dT%H:00:00Z', time.gmtime(debuts[-1]))

    def champs(res):
        # Valeurs du C qui dépendent de l'horloge : vérifiées ici, puis remplacées par des jetons.
        for (_, _, _, c, _) in CHAMPS_C:
            if not c:
                continue
            r = (c.get('closure') or {}).get('last_recovery')
            if isinstance(r, dict) and r.get('origin') == 'recovery' and r.get('outcome') == 'error' \
                    and r.get('failed_phase') == 'ecriture' and r.get('period_start') == periode \
                    and {'reprise', 'snapshot', 'ecriture'} <= set(r.get('phases_ms', {})):
                c['closure']['last_recovery'] = '<reprise>'
            lf = c.get('last_failure') or {}
            if isinstance(lf.get('at'), str) and HEURE_MS.match(lf['at']):
                lf['at'] = '<heure>'
            if lf.get('period_start') == periode:
                lf['period_start'] = '<période>'
        return attendu(res)

    sc.champs_c = champs
    return sc


def premier_tow(epoques):
    """Temps de la semaine GPS (ms) du premier message MSM GPS (1071 à 1077) du jeu."""
    e = b''.join(epoques)
    i = 0
    while i + 6 <= len(e):
        if e[i] != 0xd3:
            i += 1
            continue
        n = ((e[i + 1] & 3) << 8) | e[i + 2]
        m = e[i + 3:i + 3 + n]
        v = int.from_bytes(m[:8].ljust(8, b'\0'), 'big')
        if 1071 <= v >> 52 <= 1077:
            return (v >> 10) & ((1 << 30) - 1)
        i += n + 6
    raise SystemExit('jeu rtcm sans message MSM GPS')


def s_rinex_nom():
    """Tampon RTCM lisible laissé par un arrêt dans une heure passée : repris au démarrage et écrit en
    RINEX par les deux Stations ; fichiers comparés (dates masquées), l'organisme de l'en-tête compris
    (« RTKC Station » en C, « Station de RTK Community » dans le Rust : écart déclaré dans NOMS)."""
    toml = ENTETE + '''
[[pipeline]]
id = "base"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{r1}"

[[pipeline.output]]
kind = "rinex"
dir = "rinex"
'''
    # Heure passée qui contient les époques du jeu : le RTCM ne donne que le temps de la semaine GPS
    # (TOW) ; on prend la dernière semaine où cette heure est déjà finie.
    tow = premier_tow(EPOQUES)
    t = 315964800 + tow // 1000 - 18  # début de semaine GPS (1980-01-06), puis secondes intercalaires
    while t + 604800 < time.time() - 3600:
        t += 604800
    debut = t // 3600 * 3600

    def prepa(ctx):
        jour = time.strftime('%Y%m%d', time.gmtime(debut))
        os.makedirs(os.path.join(ctx['dir'], 'rinex', jour), exist_ok=True)
        with open(os.path.join(ctx['dir'], 'rinex', jour, f'.spool-{debut}.rtcm'), 'wb') as f:
            f.write(b''.join(EPOQUES))

    sc = Scenario('rinex-nom', toml, [lambda p: Recepteur(p['r1'], [])], [], attente=3.0, fichiers_dir='rinex', prepa=prepa)
    sc.taille_rinex = True
    # scénario du lot Station Vigie, ajouté après le gel de station/gel-bancs/chaines.json.gz
    sc.hors_reference = True
    periode = time.strftime('%Y-%m-%dT%H:00:00Z', time.gmtime(debut))

    def champs(_res):
        # Clôture de la reprise, propre au C : réussie, sur la bonne heure ; durées et instant masqués.
        for (_, _, _, c, _) in CHAMPS_C:
            r = (c or {}).get('closure', {}).get('last_recovery')
            if isinstance(r, dict) and r.get('period_start') == periode and HEURE_MS.match(r.get('started_at') or '') \
                    and isinstance(r.get('duration_ms'), int):
                r['started_at'], r['duration_ms'] = '<heure>', '<ms>'
                r['phases_ms'] = sorted(r.get('phases_ms', {}))
        return [('base', 0, {'closure': {'count': 0, 'failed': 0, 'failed_recoveries': 0, 'last': None, 'recoveries': 1,
                                         'last_recovery': {'duration_ms': '<ms>', 'failed_phase': None, 'origin': 'recovery',
                                                           'outcome': 'ok', 'period_start': periode,
                                                           'phases_ms': ['ecriture', 'nettoyage', 'publication', 'reprise', 'snapshot'],
                                                           'started_at': '<heure>'}},
                             'last_failure': None})]
    sc.champs_c = champs
    return sc


def s_entree_ntrip(nom, jeu_nom, mode):
    toml = ENTETE + '''
[[pipeline]]
id = "base"

[[pipeline.input]]
kind = "ntrip"
host = "127.0.0.1"
port = {c1}
mountpoint = "BRUT"
user = "u"
password_file = "secrets/caster"

[[pipeline.output]]
kind = "tcp_server"
listen = "127.0.0.1:{tcp}"
'''
    return Scenario(nom, toml, [lambda p: CasterEntree(p['c1'], mode, jeu(jeu_nom))], [('tcp', None, 6)], attente=3.5)


def s_erreurs():
    toml = ENTETE + '''
[[pipeline]]
id = "base"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{r2}"

[[pipeline.input]]
kind = "ntrip"
host = "127.0.0.1"
port = {c1}
mountpoint = "X"

[[pipeline.input]]
kind = "ntrip"
host = "127.0.0.1"
port = {c2}
mountpoint = "Y"

[[pipeline.input]]
kind = "file"
path = "absent.rtcm"

[[pipeline]]
id = "autres"

[[pipeline.input]]
kind = "ntrip"
host = "127.0.0.1"
port = {s3}
mountpoint = "Z"

[[pipeline.output]]
kind = "tcp_server"
listen = "127.0.0.1:{occupe}"

[[pipeline.output]]
kind = "serial"
device = "/nonexistent/ttyBANC"
baud = 115200

[[pipeline.input]]
kind = "serial"
device = "/nonexistent/ttyRX"
baud = 115200

[[pipeline]]
id = "sources"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{r1}"

[[pipeline.output]]
kind = "ntrip"
host = "127.0.0.1"
port = {s1}
mountpoint = "PRIS"
password_file = "secrets/caster"

[[pipeline.output]]
kind = "ntrip"
host = "127.0.0.1"
port = {s2}
mountpoint = "MDP"
password_file = "secrets/caster"

[[pipeline.output]]
kind = "ntrip"
host = "127.0.0.1"
port = {s3}
mountpoint = "V1"
version = 1
password_file = "secrets/caster"

[[pipeline.output]]
kind = "ntrip"
host = "127.0.0.1"
port = {r2}
mountpoint = "FERME"
password_file = "secrets/caster"
'''

    def prepa(ctx):
        s = ecouteur(ctx['ports']['occupe'])
        ctx['fin'] = lambda: (s.close(), {})[1]

    return Scenario('erreurs', toml,
                    [lambda p: CasterEntree(p['c1'], '401'), lambda p: CasterEntree(p['c2'], 'table'),
                     lambda p: Recepteur(p['r1'], EPOQUES[:3]), lambda p: CasterSource(p['s1'], '409'),
                     lambda p: CasterSource(p['s2'], '401'), lambda p: CasterSource(p['s3'], 'bad')],
                    attente=3.0, prepa=prepa)


def s_fichier_serie():
    toml = ENTETE + '''
[[pipeline]]
id = "rejeu"

[[pipeline.input]]
kind = "file"
path = "rejeu.rtcm"

[[pipeline.output]]
kind = "file"
dir = "archives"

[[pipeline]]
id = "serie"

[[pipeline.input]]
kind = "serial"
device = "{pty_in}"
baud = 115200

[[pipeline.output]]
kind = "serial"
device = "{pty_out}"
baud = 38400

[[pipeline]]
id = "suit"

[[pipeline.input]]
kind = "chain"
id = "serie"

[[pipeline.output]]
kind = "tcp_server"
listen = "127.0.0.1:{tcp}"
'''

    def prepa(ctx):
        d = ctx['dir']
        mi, si = pty.openpty()
        mo, so = pty.openpty()
        for fd in (si, so):
            tty.setraw(fd)
        ctx['toml'] = {'pty_in': os.ttyname(si), 'pty_out': os.ttyname(so)}
        recu = []

        def lire():
            fin = time.time() + 8 * LENT
            b = b''
            os.set_blocking(mo, False)
            while time.time() < fin:
                try:
                    b += os.read(mo, 65536)
                except BlockingIOError:
                    time.sleep(0.05)
                except OSError:
                    break
            recu.append(b)

        t = threading.Thread(target=lire, daemon=True)
        t.start()

        def go():
            # Le fichier n'apparaît qu'une fois la station lancée : la sortie « fichiers » du Rust
            # s'abonne au flux dans sa propre tâche, et un fichier présent dès le départ ferait
            # perdre ou non les premières trames selon l'ordre de démarrage des tâches.
            with open(os.path.join(d, 'rejeu.rtcm'), 'wb') as f:
                f.write(b''.join(EPOQUES[:4]))
            for e in EPOQUES[:5]:
                os.write(mi, e)
                time.sleep(0.25 * LENT)

        def fin():
            t.join(20)
            for fd in (mi, si, mo, so):
                try:
                    os.close(fd)
                except OSError:
                    pass
            return {'serie_sortie': recu[0] if recu else b''}

        ctx['go'] = go
        ctx['fin'] = fin

    sc = Scenario('fichier-serie', toml, [], [('tcp', None, 5)], attente=3.0, fichiers_dir='archives', prepa=prepa)
    # Seule « suit » lit une autre chaîne : elle seule est dite dérivée par le C.
    sc.champs_c = lambda res: [('suit', 'derived', True)]
    return sc


def s_flux():
    toml = ENTETE + '''
[[pipeline]]
id = "base"
enabled = false

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{r1}"
'''

    def apres(ports, ctx):
        r = {}
        for q in ('/api/flux/history?minutes=abc', '/api/flux/history?points=', '/api/flux/history?minutes=1&minutes=2',
                  '/api/flux/history?points=99999999999999999999999', '/api/flux/history?minutes=99999999999999999999x', '/api/flux/history?minutes=%2B5&x=1',
                  '/api/flux/report?hours=x'):
            st, ct, b = requete(ports['api'], q)
            if st == 200:
                b = sorted(json.loads(b).keys()) if isinstance(json.loads(b), dict) else type(json.loads(b)).__name__
            r[q] = (st, ct, b)
        return r

    return Scenario('flux', toml, [], [], apres, attente=0.5)


def masque_copie(n):
    n = re.sub(r'[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}', '<uuid>', n)
    return re.sub(r'\d', '9', n)


NMEA = b'$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A\r\n'


class Branchement:
    """Détection à chaud (hotplug.rs) : dossier des noms stables propre au scénario, liens vers
    des pty ; un faux u-blox émet du RTCM, un adaptateur FTDI du NMEA, un Septentrio se tait et un
    second port d'un récepteur déjà configuré. `auto` : ajout de la chaîne puis relance (76)."""

    def __init__(self, nom, auto):
        self.nom, self.auto = nom, auto

    def jouer(self, binaire, prefixe, tag):
        d = os.path.join(RACINE, f'{self.nom}-{tag}')
        byid = os.path.join(d, 'by-id')
        os.makedirs(byid)
        ptys = {}
        noms = ['usb-u-blox_AG_-_www.u-blox.com_u-blox_GNSS_receiver-if00']
        if not self.auto:
            noms += ['usb-FTDI_FT230X_Basic_UART_FX000001-if00-port0', 'usb-Septentrio_GNSS_3011-if00',
                     'usb-Septentrio_GNSS_3011-if02']
        for n in noms:
            m, s = pty.openpty()
            # Le banc émet par le maître. Un esclave conservé ouvert simulerait un autre lecteur.
            # Préparer le débit du relevé Rust, sans compter sur un changement par la Station.
            ptys[n] = m
            try:
                tty.setraw(s)
                mode = termios.tcgetattr(s)
                mode[4] = mode[5] = termios.B115200
                termios.tcsetattr(s, termios.TCSANOW, mode)
                if termios.tcgetattr(s)[4:6] != [termios.B115200, termios.B115200]:
                    raise RuntimeError(f'{n} : le pseudo-terminal ne conserve pas 115200 bauds')
                os.symlink(os.ttyname(s), os.path.join(byid, n))
            finally:
                os.close(s)
        api = self.ports['api']
        auto = 'true' if self.auto else 'false'
        toml = ENTETE.replace('name = "Banc chaînes"\n', f'name = "Banc chaînes"\nauto_receivers = {auto}\n').format(api=api)
        if not self.auto:
            toml += f'''
[[pipeline]]
id = "septentrio"

[[pipeline.input]]
kind = "serial"
device = "{byid}/usb-Septentrio_GNSS_3011-if00"
baud = 115200
'''
        else:
            toml += '\n[[pipeline]]\nid = "base"\nenabled = false\n\n[[pipeline.input]]\nkind = "tcp"\naddress = "127.0.0.1:9"\n'
        with open(os.path.join(d, 'station.toml'), 'w') as f:
            f.write(toml)
        initial = toml.replace(d, '<dossier>')
        fin = threading.Event()

        def emettre():
            while not fin.is_set():
                for e in EPOQUES:
                    for nom, donnees in zip(noms, (e, NMEA)):
                        try:
                            os.write(ptys[nom], donnees)
                        except OSError:
                            # La Station peut ne pas avoir encore ouvert cet esclave.
                            pass
                    if fin.wait(0.2 * LENT):
                        return

        t = threading.Thread(target=emettre, daemon=True)
        t.start()
        os.environ['STATION_SERIAL_BY_ID'] = byid
        try:
            proc = lancer(binaire, d, api, prefixe)
        finally:
            del os.environ['STATION_SERIAL_BY_ID']
        res = {}
        if self.auto:
            try:
                res['code'] = proc.wait(timeout=40 * LENT)
            except subprocess.TimeoutExpired:
                proc.kill()
                res['code'] = 'pas de relance'
        else:
            time.sleep(17 * LENT)
            _, _, b = requete(api, '/api/devices')
            v = json.loads(b)
            for dev in v.get('devices', []):
                dev['tty'] = '<pts>' if dev.get('tty') else dev.get('tty')
                if dev.get('detection'):
                    dev['detection']['at_utc'] = '<date>'
                dev['used_by'] = [masquer(u) for u in dev.get('used_by', [])]
                for u in dev['used_by']:
                    u.pop('now', None)
            res['devices'] = json.dumps(v, sort_keys=True).replace(d, '<dossier>')
            proc.send_signal(signal.SIGTERM)
            try:
                proc.wait(timeout=30)
            except subprocess.TimeoutExpired:
                proc.kill()
        fin.set()
        t.join(5)
        for m in ptys.values():
            os.close(m)
        res['station.toml'] = open(os.path.join(d, 'station.toml')).read().replace(d, '<dossier>')
        res['_initial'] = initial
        j = os.path.join(d, 'reglages.jsonl')
        if os.path.exists(j):
            lignes = [json.loads(x) for x in open(j).read().splitlines() if x.strip()]
            for x in lignes:
                x['at_utc'] = '<date>'
                if isinstance(x.get('backup'), str):
                    x['backup'] = masque_copie(x['backup'].replace(d, '<dossier>'))
                x['what'] = x.get('what', '').replace(d, '<dossier>')
            res['journal'] = lignes
        res['copies'] = sorted(masque_copie(n) for n in os.listdir(d) if n.startswith('station.toml.'))
        return res

    def comparer(self):
        self.ports = {'api': port_libre()}
        a = self.jouer(RUST, [], 'rust')
        b = self.jouer(CBIN, PREFIXE, 'c')
        initial = a.pop('_initial')
        b.pop('_initial')
        if self.auto:
            # Écart voulu du 16/12/2026 (docs/migration-c/ecarts-station-tout-pro.md, T7) : le
            # Rust (oracle) ajoute la chaîne du récepteur branché puis relance (code 76) ; la
            # Station C23 ne l'ajoute JAMAIS toute seule, même avec `auto_receivers = true` : elle le
            # propose, et le rôle se choisit à la main. Vérifié ici sur l'oracle (il ajoute bien),
            # puis sur le C : aucune relance, station.toml inchangé, aucune copie, aucun journal.
            with JUGE.fait_du_rust('oracle Rust ajoute la chaîne et relance (76)'):
                comparer(f'{self.nom} : oracle Rust ajoute et relance (76)', a.get('code'), 76)
            a = {'code': 'pas de relance', 'station.toml': initial, 'copies': []}
            if JUGE.geler:
                # banc figé, gel : la place C tient aussi le Rust (qui ajoute) ; ce qu'on attend du C
                # est écrit à sa place, comme la comparaison côte à côte l'attend
                b = dict(a)
        for k in sorted(set(a) | set(b)):
            comparer(f'{self.nom} : {k}', a.get(k), b.get(k))


def main():
    essai_port_libre()
    essai_noms()
    with JUGE.auto_essai('meme_heure'):
        essai_meme_heure()
    shutil.rmtree(RACINE, ignore_errors=True)
    os.makedirs(RACINE)
    if not EPOQUES:
        raise SystemExit(f'jeux absents dans {JEUX} (station-chaines-oracle --jeux {JEUX})')
    for s in (s_tcp(), s_rinex_reprise(), s_rinex_nom(), s_entree_ntrip('ntrip-ubx', 'ubx', 'v2'), s_entree_ntrip('ntrip-sbf-icy', 'sbf', 'icy'),
              s_entree_ntrip('ntrip-fin', 'rtcm', 'fin'), s_entree_ntrip('ntrip-bizarre', 'rtcm', 'bizarre'),
              s_erreurs(), s_fichier_serie(), s_flux(), Branchement("branchement", False),
              Branchement("branchement-ajout", True)):
        if not os.environ.get("SC_SCENARIOS") or s.nom in os.environ["SC_SCENARIOS"].split(","):
            if getattr(s, 'hors_reference', False):
                JUGE.hors_reference(s.nom, s.comparer)
            else:
                s.comparer()
    COMPTE['ecarts'] += JUGE.fin(COMPTE['ecarts'])
    print(f'banc chaînes : {COMPTE["comparaisons"]} comparaisons, {COMPTE["ecarts"]} écarts')
    if COMPTE['ecarts']:
        sys.exit(1)
    shutil.rmtree(RACINE, ignore_errors=True)


JUGE = charger_gel().juge('chaines', globals())
main()

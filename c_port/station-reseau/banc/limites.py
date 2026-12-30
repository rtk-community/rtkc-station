# SPDX-License-Identifier: AGPL-3.0-or-later
"""Essai des limites de la page web, Station C seule (st_cnx.h) :

  1. corps : petite limite sur toutes les routes, que l'appelant ait une session ou non ; un envoi non
     fini n'est pas gardé en mémoire ;
  2. envoi de fichier : une mise à jour avec une session (cookie ou mot de passe de l'en-tête) et un
     firmware avec le jeton de la maintenance passent, en-têtes coupés en morceaux ou corps par
     morceaux compris ; sans ce droit, ils sont refusés, même sur une connexion qui l'avait ;
  3. en-têtes sans fin et rafale de mauvais mots de passe : la page répond toujours ;
  4. téléchargements coupés par le client : les suivants passent ;
  5. contrôle d'un gros fichier RINEX : la page répond pendant le calcul, la file est bornée, un client
     parti ou un arrêt pendant le calcul ne gênent rien ;
  6. simulation d'apt-get : une seule à la fois ;
  7. connexions muettes : limite par adresse et en tout, descripteurs épuisés sans tourner à vide ;
  8. octets reçus pendant une réponse et taille de morceau sans fin : connexion close, mémoire bornée ;
  9. « Expect: 100-continue » : refus immédiat d'un gros corps sans droit, accord dans les autres cas ;
 10. Station neuve : même petite limite sans cookie en local.

  unshare -rn python3 -I banc/limites.py <rtkc-station C> [préfixe…]

Le firmware est un fichier d'essai refusé avant tout dialogue : aucun récepteur, même simulé, ne reçoit
de commande. Code 0 si tout est conforme ; 1 sinon, avec la liste des écarts."""
import base64
import fcntl
import http.client
import json
import os
import re
import resource
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

CBIN, PREFIXE = sys.argv[1], sys.argv[2:]
# Programme instrumenté ou lent : durées élargies, mémoire non jugée.
LENT = bool(PREFIXE) or 'ASAN_OPTIONS' in os.environ
ATTENTE_MAX = 5.0 if LENT else 0.5
COMPTE = {'controles': 0, 'echecs': 0}
MDP = 'motdepasse-du-banc'
LAN, VOISIN, AUTRE = '10.9.9.1', '10.9.9.2', '10.9.9.3'
JOUR = '20261223'
VIDE = 'TEST00FRA_R_20263570000_01D_30S_MO.rnx'    # 200 Mo de trou, à télécharger
LONG = 'TEST00FRA_R_20263560000_01D_30S_MO.rnx'    # près de 500 000 lignes, à contrôler
COURT = 'TEST00FRA_R_20263550000_01D_30S_MO.rnx'
CONFIG = '''[station]
name = "Essai des limites"

[api]
listen = "0.0.0.0:{port}"

[[pipeline]]
id = "base"

[pipeline.station]
station_id = 0

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{recepteur}"

[[pipeline.output]]
kind = "rinex"
dir = "rinex"
'''


def controle(nom, ok, detail=''):
    COMPTE['controles'] += 1
    if not ok:
        COMPTE['echecs'] += 1
    print(('ok    ' if ok else 'ÉCHEC ') + nom + (f' : {detail}' if detail != '' else ''), flush=True)


def adresses():
    """Boucle locale de l'espace réseau privé, avec 10.0.0.0/8 en plus de 127.0.0.0/8."""
    if len(socket.if_nameindex()) != 1:
        sys.exit('limites.py : à lancer par « unshare -rn » (espace réseau privé)')
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    for nom, ip in ((b'lo', '127.0.0.1'), (b'lo:1', LAN)):
        fcntl.ioctl(s, 0x8916, struct.pack('16sHH4s8x', nom, socket.AF_INET, 0, socket.inet_aton(ip)))
        fcntl.ioctl(s, 0x8914, struct.pack('16sH', nom, 0x1 | 0x40))
    s.close()


PORTS = [20000 + (os.getpid() * 97) % 10000]


def port_libre():
    """Port d'écoute d'une station, hors de la plage éphémère du noyau : une connexion fermée de ce
    banc (10.9.9.2, 10.9.9.3…) peut y garder un port quelque temps, ce qu'un essai sur 127.0.0.1 ne
    voit pas, et la station, qui écoute sur toutes les adresses, est alors refusée (25/12/2026)."""
    while True:
        PORTS[0] += 1
        with socket.socket() as s:
            try:
                s.bind(('127.0.0.1', PORTS[0]))
                return PORTS[0]
            except OSError:
                continue


def attend(vrai, delai=30.0):
    """Attend que vrai() le soit (machine chargée, valgrind) ; rend sa dernière valeur."""
    fin = time.time() + delai
    while not vrai() and time.time() < fin:
        time.sleep(0.1)
    return vrai()


def ligne(texte, nom):
    return (texte.ljust(60) + nom).ljust(80)


def rinex(chemin, lignes):
    tete = [ligne('     3.04           OBSERVATION DATA    M', 'RINEX VERSION / TYPE'),
            ligne('G    4 C1C L1C D1C S1C', 'SYS / # / OBS TYPES'), ligne('    30.000', 'INTERVAL'),
            ligne('', 'END OF HEADER')]
    corps = ''.join('G%02d  20000000.000   105000000.000\n' % g for g in range(1, 31))
    with open(chemin, 'w') as f:
        f.write('\n'.join(tete) + '\n')
        for t in range(lignes // 31):
            f.write('> 2026 12 23 %02d %02d %02d.0000000  0 30\n' % (t // 3600 % 24, t // 60 % 60, t % 60) + corps)


class Station:
    def __init__(self, dossier, **limites):
        self.d, self.port = dossier, port_libre()
        self.muet = socket.create_server(('127.0.0.1', 0))
        os.makedirs(f'{dossier}/rinex/{JOUR}')
        os.makedirs(f'{dossier}/secrets', mode=0o700)
        os.makedirs(f'{dossier}/bin')
        with open(f'{dossier}/bin/apt-get', 'w') as f:
            f.write(f'#!/bin/sh\necho x >> {dossier}/apt.log\nsleep 2\n')
        os.chmod(f'{dossier}/bin/apt-get', 0o755)
        with open(f'{dossier}/rinex/{JOUR}/{VIDE}', 'wb') as f:
            f.truncate(200 << 20)
        rinex(f'{dossier}/rinex/{JOUR}/{LONG}', 480000)
        rinex(f'{dossier}/rinex/{JOUR}/{COURT}', 3100)
        with open(f'{dossier}/station.toml', 'w') as f:
            f.write(CONFIG.format(port=self.port, recepteur=self.muet.getsockname()[1]))
        os.chmod(f'{dossier}/station.toml', 0o600)
        self.lance(**limites)

    def lance(self, ecoute=None, descripteurs=None):
        env = {k: v for k, v in os.environ.items()
               if k.lower() not in ('http_proxy', 'https_proxy', 'all_proxy', 'no_proxy', 'station_allowed_hosts')}
        env.update(STATION_CONFIG=f'{self.d}/station.toml', STATION_BASE_DIR=self.d, STATION_STATE_DIR=self.d,
                   PATH=f'{self.d}/bin:' + env['PATH'])
        materiel = self.d + '.ports'
        os.makedirs(materiel + '/sys/class/tty', exist_ok=True)
        for nom in ('by-id', 'by-path'):
            os.makedirs(materiel + '/dev/serial/' + nom, exist_ok=True)
        env.update(STATION_DEV_DIR=materiel + '/dev', STATION_SYS_DIR=materiel + '/sys',
                   STATION_SERIAL_BY_ID=materiel + '/dev/serial/by-id',
                   STATION_SERIAL_BY_PATH=materiel + '/dev/serial/by-path')
        env.pop('STATION_ADD_RECEIVER', None)
        # Les visiteurs du banc, sur 127.0.0.1, tiennent lieu d'appareils du réseau local.
        env['STATION_LOCAL_NETWORKS'] = '127.0.0.0/8'
        if ecoute:  # sans configuration, le premier démarrage écrit cette adresse
            env['STATION_LISTEN'] = ecoute
        poser = (lambda: resource.setrlimit(resource.RLIMIT_NOFILE, (descripteurs,) * 2)) if descripteurs else None
        self.log = open(f'{self.d}/station.log', 'a')
        self.p = subprocess.Popen(PREFIXE + [CBIN], env=env,
                                  cwd=self.d, stdout=self.log, stderr=self.log, preexec_fn=poser)
        fin = time.time() + (300 if LENT else 30)
        while time.time() < fin and self.p.poll() is None:
            try:
                socket.create_connection(('127.0.0.1', self.port), timeout=0.2).close()
                return
            except OSError:
                time.sleep(0.1)
        self.p.kill()
        raise SystemExit(f'{CBIN} ne répond pas : {self.journal()[-3000:]}')

    def journal(self):
        with open(f'{self.d}/station.log', errors='replace') as f:
            return f.read()

    def arrete(self):
        """Code de sortie et durée de l'arrêt."""
        t = time.time()
        if self.p.poll() is None:
            self.p.send_signal(signal.SIGTERM)
        try:
            return self.p.wait(timeout=300 if LENT else 20), time.time() - t
        except subprocess.TimeoutExpired:
            self.p.kill()
            return self.p.wait(), time.time() - t
        finally:
            self.log.close()

    lecteur = {}  # en-têtes des lectures : session, une fois ouverte

    def cookie(self):
        return ''.join(f'{k}: {v}\r\n' for k, v in self.lecteur.items())

    def requete(self, methode, chemin, corps=None, entetes=None, con=None, morceaux=False):
        c = con or http.client.HTTPConnection('127.0.0.1', self.port, timeout=300 if LENT else 60)
        h = {'Host': f'127.0.0.1:{self.port}'}
        if corps is not None:
            h['Content-Type'] = 'application/json'
        elif chemin.startswith('/api/'):
            h.update(self.lecteur)
        h.update(entetes or {})
        try:
            c.request(methode, chemin, body=corps, headers=h, encode_chunked=morceaux)
            r = c.getresponse()
            return r.status, {k.lower(): v for k, v in r.getheaders()}, r.read()
        except (OSError, http.client.HTTPException) as e:
            return -1, {}, type(e).__name__.encode()
        finally:
            if con is None:
                c.close()

    def memoire(self, champ):
        """Mo occupés (VmRSS) ou au plus haut (VmHWM)."""
        with open(f'/proc/{self.p.pid}/status') as f:
            return int(re.search(champ + r':\s+(\d+)', f.read()).group(1)) / 1024

    def tics(self):
        with open(f'/proc/{self.p.pid}/stat') as f:
            return sum(map(int, f.read().rsplit(')', 1)[1].split()[11:13]))

    def connexion(self, depuis=None, vers='127.0.0.1'):
        return socket.create_connection((vers, self.port), timeout=10, source_address=(depuis, 0) if depuis else None)


class Attente:
    """Plus longue attente de /health pendant un bloc : la page et les corrections ont la même boucle."""

    def __init__(self, s):
        self.s, self.max, self.fin = s, 0.0, False

    def __enter__(self):
        self.t = threading.Thread(target=self.boucle)
        self.t.start()
        time.sleep(0.1)
        return self

    def boucle(self):
        while not self.fin:
            t = time.time()
            if self.s.requete('GET', '/health')[0] not in (200, 503):
                self.max = 999.0
            self.max = max(self.max, time.time() - t)
            time.sleep(0.02)

    def __exit__(self, *a):
        time.sleep(0.1)
        self.fin = True
        self.t.join()


def code(b):
    try:
        return json.loads(b).get('code')
    except (ValueError, AttributeError):
        return None


def corps_ordinaires(s, ck):
    gros = b'{"a":[' + b'0,' * (8 << 19) + b'0]}'
    petit = b'{"a":[' + b'0,' * (100 << 10) + b'0]}'
    avant = s.memoire('VmHWM')
    with Attente(s) as a:
        for nom, h in (('sans session', {}), ('avec une session', ck)):
            for ch in ('/api/settings/apply', '/api/login', '/api/position/parse', '/api/vigie/restauration/apercu'):
                st, _, _ = s.requete('POST', ch, gros, h)
                controle(f'corps de 8 Mio refusé, {nom}, {ch}', st == 413, st)
    pic = s.memoire('VmHWM') - avant
    controle('corps refusés : mémoire', LENT or pic < 20, f'{pic:.0f} Mo de plus')
    controle('corps refusés : page', a.max < ATTENTE_MAX, f'{a.max:.2f} s')
    st, _, b = s.requete('POST', '/api/settings/apply', petit)
    controle('corps de 200 Kio sans session', st == 401, st)
    st, _, b = s.requete('POST', '/api/settings/apply', petit, ck)
    controle('corps de 200 Kio lu', st == 422, st)
    # Envois annoncés à 120 Mo et jamais finis.
    avant, ouvertes = s.memoire('VmRSS'), []
    for _ in range(2):
        c = s.connexion()
        ouvertes.append(c)
        c.sendall(b'POST /api/login HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n'
                  b'Content-Length: 120000000\r\n\r\n')
        try:
            for _ in range(60):
                c.sendall(bytes(1 << 20))
        except OSError:
            pass
    time.sleep(0.5)
    pris = s.memoire('VmRSS') - avant
    controle('envois non finis : mémoire', LENT or pris < 20, f'{pris:.0f} Mo de plus')
    for c in ouvertes:
        c.close()


def verse(c, bloc, mio):
    """Envoie jusqu'à mio Mio sans rien lire ; vrai si la Station ferme avant la fin."""
    c.settimeout(60 if LENT else 20)
    try:
        for _ in range((mio << 20) // len(bloc)):
            c.sendall(bloc)
    except TimeoutError:
        return False
    except OSError:
        return True
    return attend(lambda: not vivante(c), 5)


def vivante(c):
    """Vrai si la Station accepte encore des octets sur cette connexion."""
    try:
        c.sendall(b'a')
        return True
    except OSError:
        return False


def tampon_borne(s):
    hote, bloc = b'Host: 127.0.0.1\r\n', b'1' * 65536
    fichiers = f'/api/records/file?pipeline=base&index=0&path={JOUR}/{VIDE}'
    controle_rinex = f'/api/records/check?pipeline=base&index=0&path={JOUR}/{LONG}'
    morceaux = b' HTTP/1.1\r\n' + hote + b'Transfer-Encoding: chunked\r\n\r\n'
    # Dernière valeur : Mo admis (le contrôle RINEX lit tout son fichier).
    for nom, tete, attendre, admis in (
            ('pendant un téléchargement non lu', f'GET {fichiers} HTTP/1.1\r\n'.encode() + hote + b'\r\n', True, 8),
            ('pendant un contrôle RINEX', f'GET {controle_rinex} HTTP/1.1\r\n'.encode() + hote + b'\r\n', False, 40),
            ('taille de morceau sans fin, POST', b'POST /api/login' + morceaux, False, 8),
            ('taille de morceau sans fin, GET', b'GET /health' + morceaux, False, 8)):
        haut, avant, tics = s.memoire('VmHWM'), s.memoire('VmRSS'), s.tics()
        c = s.connexion()
        c.sendall(tete)
        if attendre:
            c.recv(200)
        close = verse(c, bloc, 48)
        pic = max(s.memoire('VmHWM') - haut, s.memoire('VmRSS') - avant)
        calcul = (s.tics() - tics) / os.sysconf('SC_CLK_TCK')
        c.close()
        controle(f'{nom} : connexion close', close)
        controle(f'{nom} : mémoire', LENT or pic < admis, f'{pic:.0f} Mo de plus')
        controle(f'{nom} : calcul', LENT or calcul < 2, f'{calcul:.2f} s')
    # Deux demandes d'un coup : la deuxième attend dans le tampon, elle est servie.
    c = s.connexion()
    c.settimeout(60)
    c.sendall((b'GET /health HTTP/1.1\r\n' + hote + b'\r\n') + b'POST /api/login HTTP/1.1\r\n' + hote +
              b'Connection: close\r\nContent-Type: application/json\r\nContent-Length: 100000\r\n\r\n' +
              b' ' * 100000)
    recu = b''
    try:
        while b := c.recv(65536):
            recu += b
    except OSError:
        pass
    c.close()
    n = len(re.findall(rb'HTTP/1\.1 \d{3} ', recu))
    controle('deux demandes envoyées ensemble : deux réponses', n == 2, n)


def attend_accord(s, ck):
    """Client strict : il n'envoie le corps qu'après « 100 Continue »."""
    maj = '/api/update/upload?sha256=' + '0' * 64

    def demande(chemin, n, plus='', con=None):
        c = con or s.connexion()
        c.settimeout(60 if LENT else 5)
        c.sendall(f'POST {chemin} HTTP/1.1\r\nHost: 127.0.0.1\r\nExpect: 100-continue\r\n{plus}'
                  f'Content-Length: {n}\r\n\r\n'.encode())
        try:
            r = c.recv(4096)
        except OSError:
            r = b''
        return c, r

    def suite(c, n):
        c.sendall(bytes(n))
        try:
            return c.recv(4096)[9:12]
        except OSError:
            return b''
    c, r = demande(maj, 20 << 20)
    controle('gros corps sans droit, client qui attend : 413 aussitôt', r.startswith(b'HTTP/1.1 413 '), r[:30])
    c.close()
    c, r = demande('/api/login', 20 << 20, f'Cookie: {ck["Cookie"]}\r\n')
    controle('gros corps, autre route, client qui attend : 413 aussitôt', r.startswith(b'HTTP/1.1 413 '), r[:30])
    c.close()
    c, r = demande(maj, 2 << 20, f'Cookie: {ck["Cookie"]}\r\n')
    st = suite(c, 2 << 20) if r.startswith(b'HTTP/1.1 100 ') else b''
    controle('mise à jour, client qui attend : accord puis reçue', st == b'422', (r[:20], st))
    c.close()
    c, r = demande(maj, 1000)
    st = suite(c, 1000) if r.startswith(b'HTTP/1.1 100 ') else b''
    controle('petit corps, client qui attend : accord puis réponse', st == b'401', (r[:20], st))
    c.close()
    c = s.connexion()
    c.settimeout(60)
    c.sendall(b'GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n')
    c.recv(65536)
    time.sleep(0.2)
    c, r = demande(maj, 20 << 20, '', c)
    controle('même chose après une lecture : 413 aussitôt', b'HTTP/1.1 413 ' in r, r[:30])
    c.close()


def envois(s, ck):
    maj, fichier = '/api/update/upload?sha256=' + '0' * 64, bytes(20 << 20)
    binaire = {'Content-Type': 'application/octet-stream'}
    basic = {'Authorization': 'Basic ' + base64.b64encode(b'x:' + MDP.encode()).decode()}
    faux = {'Authorization': 'Basic ' + base64.b64encode(b'x:mauvais').decode()}
    # Manifeste absent : la route refuse elle-même (422), donc après avoir reçu le fichier.
    for nom, h in (('session', ck), ("mot de passe de l'en-tête", basic)):
        st, _, b = s.requete('POST', maj, fichier, {**binaire, **h})
        controle(f'mise à jour de 20 Mio, {nom} : reçue', (st, code(b)) == (422, 'update_refused'), f'{st} {b[:90]}')
    st, _, b = s.requete('POST', maj, bytes((128 << 20) - 1), {**binaire, **ck})
    controle('mise à jour de 128 Mio : reçue', (st, code(b)) == (422, 'update_refused'), f'{st} {b[:90]}')
    st, _, b = s.requete('POST', maj, (bytes(1 << 20) for _ in range(5)), {**binaire, **ck}, morceaux=True)
    controle('mise à jour par morceaux : reçue', (st, code(b)) == (422, 'update_refused'), f'{st} {b[:90]}')
    inconnue = {'Cookie': 'rtkc_session=' + 'A' * 43}
    for nom, h in (('sans session', {}), ('session inconnue', inconnue), ('mauvais mot de passe', faux)):
        st, _, b = s.requete('POST', maj, fichier, {**binaire, **h})
        controle(f'mise à jour de 20 Mio, {nom} : refusée', st == 413, f'{st} {b[:60]}')
    st, _, b = s.requete('POST', maj, bytes(1000), binaire)
    controle('petit envoi sans session : 401', st == 401, st)
    # En-têtes qui arrivent octet par octet, puis le corps.
    c = s.connexion()
    tete = (f'POST {maj} HTTP/1.1\r\nHost: 127.0.0.1:{s.port}\r\nCookie: {ck["Cookie"]}\r\n'
            f'Content-Length: {4 << 20}\r\n\r\n').encode()
    for o in tete:
        c.sendall(bytes([o]))
        time.sleep(0.001)
    c.sendall(bytes(4 << 20))
    c.settimeout(60)
    r = c.recv(4096)
    c.close()
    controle('en-têtes coupés en morceaux : envoi reçu', r.startswith(b'HTTP/1.1 422'), r[:40])
    # La grande limite ne vaut que pour la requête qui l'a obtenue.
    con = http.client.HTTPConnection('127.0.0.1', s.port, timeout=60)
    st1 = s.requete('POST', maj, fichier, {**binaire, **ck}, con)[0]
    prise = con.sock
    st2 = s.requete('POST', maj, fichier, binaire, con)[0]
    ok = (st1, st2) == (422, 413) and prise
    controle('même connexion : le deuxième envoi, sans session, est refusé', ok, (st1, st2))
    con.close()
    con = http.client.HTTPConnection('127.0.0.1', s.port, timeout=60)
    suite = [s.requete('GET', '/health', None, {}, con)[0] in (200, 503), con.sock is not None,
             s.requete('POST', maj, fichier, {**binaire, **ck}, con)[0] == 422]
    controle('même connexion : envoi après une lecture', all(suite), suite)
    con.close()
    # Firmware : jeton de la maintenance ouverte ; un fichier de zéros est refusé avant tout dialogue.
    fw = '/api/maintenance/firmware?name=essai.bin&confirm=true'
    st, _, b = s.requete('POST', '/api/maintenance/open', b'{"pipeline":"base"}', ck)
    jeton = json.loads(b).get('token', '') if st == 200 else ''
    controle('maintenance ouverte', bool(jeton), f'{st} {b[:120]}')
    st, _, b = s.requete('POST', fw, fichier, {**binaire, **ck, 'X-Setup-Code': jeton})
    controle('firmware de 20 Mio, session et jeton : reçu', (st, code(b)) == (422, 'firmware_refused'), f'{st} {b[:120]}')
    for nom, h in (('sans jeton', ck), ('sans session', {'X-Setup-Code': jeton}), ('jeton faux', {**ck, 'X-Setup-Code': 'x' * len(jeton)})):
        st, _, b = s.requete('POST', fw, fichier, {**binaire, **h})
        controle(f'firmware de 20 Mio, {nom} : refusé', st == 413, f'{st} {b[:60]}')
    s.requete('POST', '/api/maintenance/close', json.dumps({'token': jeton}).encode(), ck)


def entetes_et_mots_de_passe(s):
    with Attente(s) as a:
        c, envoye = s.connexion(), 0
        try:
            c.sendall(b'GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nX: ')
            for _ in range(20 * 16):
                envoye += c.send(b'a' * 65536)
        except OSError:
            pass
        c.close()
    controle('en-tête sans fin : connexion close', envoye < 20 << 20, f'{envoye >> 20} Mio envoyés')
    controle('en-tête sans fin : page', a.max < ATTENTE_MAX, f'{a.max:.2f} s')
    st = s.requete('GET', '/health', None, {'X-Long': 'a' * 20000})[0]
    controle('en-tête de 20 Ko accepté', st in (200, 503), st)
    avant = s.tics()
    for k in range(60):
        h = {'Authorization': 'Basic ' + base64.b64encode(b'x:%d' % k + b'z' * 6000).decode()}
        s.requete('GET', '/health', None, h)
    calcul = (s.tics() - avant) / os.sysconf('SC_CLK_TCK')
    controle('60 mauvais mots de passe : calcul borné', LENT or calcul < 2, f'{calcul:.2f} s')


def telechargements(s):
    ch = f'/api/records/file?pipeline=base&index=0&path={JOUR}/{VIDE}'
    vus = []
    for _ in range(8):
        c = s.connexion()
        c.sendall(f'GET {ch} HTTP/1.1\r\nHost: 127.0.0.1\r\n{s.cookie()}\r\n'.encode())
        vus.append(c.recv(200)[9:12].decode())
        c.close()
        time.sleep(1 if LENT else 0.2)
    controle('téléchargements coupés : les suivants passent', vus == ['200'] * 8, vus)
    # Quatre en cours, vraiment : le cinquième attend.
    ouverts = []
    for _ in range(4):
        c = s.connexion()
        c.sendall(f'GET {ch} HTTP/1.1\r\nHost: 127.0.0.1\r\n{s.cookie()}\r\n'.encode())
        c.recv(200)
        ouverts.append(c)
    st, _, b = s.requete('GET', ch.replace(VIDE, COURT))
    controle('cinquième téléchargement en même temps : 429', (st, code(b)) == (429, 'download_busy'), st)
    for c in ouverts:
        c.close()
    attend(lambda: s.requete('GET', ch.replace(VIDE, COURT))[0] == 200)
    st, _, b = s.requete('GET', ch)
    controle('téléchargement complet ensuite', st == 200 and len(b) == 200 << 20, f'{st} {len(b)}')


def controles_rinex(s):
    ch = f'/api/records/check?pipeline=base&index=0&path={JOUR}/'
    with Attente(s) as a:
        t = time.time()
        st, _, b = s.requete('GET', ch + LONG)
        duree = time.time() - t
    ok = st == 200 and json.loads(b)['epochs'] == 480000 // 31
    controle('contrôle RINEX : résultat', ok, f'{st} en {duree:.2f} s')
    controle('contrôle RINEX : page pendant le calcul', a.max < min(ATTENTE_MAX, max(duree / 2, 0.1)), f'{a.max:.2f} s')
    st, _, b = s.requete('HEAD', ch + COURT)
    controle('contrôle RINEX : HEAD', st == 200 and b == b'', st)
    # Demandes en rafale, dont une dont le client part.
    vus, verrou = [], threading.Lock()

    def un():
        st, _, b = s.requete('GET', ch + LONG)
        with verrou:
            vus.append((st, code(b)))
    partis = [s.connexion() for _ in range(2)]
    for c in partis:
        c.sendall(f'GET {ch}{LONG} HTTP/1.1\r\nHost: 127.0.0.1\r\n{s.cookie()}\r\n'.encode())
    time.sleep(0.2)
    fils = [threading.Thread(target=un) for _ in range(20)]
    for f in fils:
        f.start()
    for c in partis:
        c.close()
    for f in fils:
        f.join()
    bons, pleins = vus.count((200, None)), vus.count((429, 'check_busy'))
    ok = bons + pleins == 20 and bons and pleins  # une place se libère à chaque contrôle fini
    controle('contrôles RINEX en rafale : file bornée', ok, f'{bons} faits, {pleins} refusés')
    st, _, b = s.requete('GET', ch + COURT)
    controle('contrôle RINEX après la rafale', st == 200, st)


def systeme(s):
    vus = []
    fils = [threading.Thread(target=lambda: vus.append(s.requete('GET', '/api/system/os')[::2])) for _ in range(6)]
    for f in fils:
        f.start()
    for f in fils:
        f.join()
    bons = [json.loads(b).get('pending') for st, b in vus if st == 200]
    controle('six lectures des mises à jour du système', len(bons) == 6 and all(p and p.get('count') == 0 for p in bons),
             bons[:1])
    with open(f'{s.d}/apt.log') as f:
        n = len(f.readlines())
    controle('une seule simulation apt-get', n == 1, n)


def ferme(c):
    """Vrai si la Station a fermé la connexion."""
    c.setblocking(False)
    try:
        return c.recv(1) == b''
    except BlockingIOError:
        return False
    except OSError:
        return True


def connexions(s):
    muettes = [s.connexion(VOISIN, LAN) for _ in range(100)]
    gardees = lambda: sum(not ferme(c) for c in muettes)
    attend(lambda: gardees() <= 32)
    n = gardees()
    controle('100 connexions muettes d’une adresse : 32 gardées', n == 32, n)
    st = [s.requete('GET', '/health')[0]]
    c = http.client.HTTPConnection(LAN, s.port, timeout=10, source_address=(AUTRE, 0))
    st.append(s.requete('GET', '/health', None, {'Host': f'{LAN}:{s.port}'}, c)[0])
    c.close()
    controle('les autres adresses sont servies', all(x in (200, 503) for x in st), st)
    for c in muettes:
        c.close()
    libre = lambda: s.requete('GET', '/health')[0] in (200, 503)
    attend(libre)
    time.sleep(0.5)
    muettes = [s.connexion() for _ in range(200)]
    attend(lambda: gardees() <= 128)
    n = gardees()
    controle('200 connexions muettes de la machine : 128 gardées', n == 128, n)
    for c in muettes:
        c.close()
    attend(libre)
    st = [s.requete('GET', '/health')[0] for _ in range(300)]
    controle('300 requêtes de suite après leur départ', all(x in (200, 503) for x in st), set(st))


def descripteurs(d):
    s = Station(d, descripteurs=90)
    try:
        muettes = [s.connexion() for _ in range(110)]
        time.sleep(0.5)
        t, j = s.tics(), len(s.journal())
        time.sleep(3)
        occupe = (s.tics() - t) / os.sysconf('SC_CLK_TCK') / 3
        j = len(s.journal()) - j
        controle('descripteurs épuisés : processeur', LENT or occupe < 0.2, f'{occupe:.0%}')
        controle('descripteurs épuisés : journal', j < 20000, f'{j} octets en 3 s')
        for c in muettes:
            c.close()
        controle('page servie après leur départ', attend(lambda: s.requete('GET', '/health')[0] in (200, 503)))
    finally:
        s.arrete()


def neuve(d):
    s = Station.__new__(Station)
    s.d, s.port = d, port_libre()
    os.makedirs(d)
    s.lance(ecoute=f'127.0.0.1:{s.port}')
    try:
        st, h, corps = s.requete('GET', '/api/login')
        controle('Station neuve : accès direct sans cookie', st == 200 and 'set-cookie' not in h and
                 json.loads(corps)['local_access'] is True, st)
        ck = {}
        st, _, b = s.requete('POST', '/api/position/parse', b'{"text":"rien d\'utile"}', ck)
        controle('Station neuve : petite demande lue', st == 422, f'{st} {b[:80]}')
        st = s.requete('POST', '/api/position/parse', b'{"text":"' + b'x' * (1 << 20) + b'"}', ck)[0]
        controle('Station neuve : corps de 1 Mio refusé', st == 413, st)
    finally:
        r = s.arrete()
        controle('Station neuve : arrêt', r[1] < 30, r)


def main():
    adresses()
    base = tempfile.mkdtemp(prefix='station-limites-')
    try:
        s = Station(os.path.join(base, 'a'))
        try:
            st, h, b = s.requete('POST', '/api/login/setup', json.dumps({'password': MDP}).encode())
            ck = {'Cookie': h.get('set-cookie', '').split(';')[0]}
            controle('mot de passe créé', st == 200 and 'rtkc_session=' in ck['Cookie'], st)
            # La limite d'envoi est choisie avant de lire le corps, à partir de la requête.
            maj = '/api/update/upload?sha256=' + '0' * 64
            for relais, attendu in (({}, 413), (ck, 422), ({'Forwarded': 'for=127.0.0.1'}, 413),
                                    ({'X-Forwarded-For': '127.0.0.1'}, 413), ({'X-Real-IP': '127.0.0.1'}, 413)):
                st, _, b = s.requete('POST', maj, bytes(2 << 20), {'Content-Type': 'application/octet-stream', **relais})
                nom = 'avec session' if relais is ck else f'sans cookie, {relais or "local"}'
                controle(f'envoi {nom}', st == attendu and
                         (attendu != 422 or code(b) == 'update_refused'), (st, b[:90]))
            # Les épreuves historiques distinguent encore sessions, mauvais mots de passe et refus.
            st, _, b = s.requete('POST', '/api/login/local', b'{"required":true}', ck)
            controle('accès local protégé demandé', st == 200, (st, b[:90]))
            st = s.requete('GET', '/api/records')[0]
            controle('lecture sans session, accès protégé', st == 401, st)
            s.lecteur = ck  # les lectures ci-dessous viennent d'un visiteur connecté
            corps_ordinaires(s, ck)
            tampon_borne(s)
            envois(s, ck)
            attend_accord(s, ck)
            telechargements(s)
            controles_rinex(s)
            systeme(s)
            connexions(s)
            entetes_et_mots_de_passe(s)
            c = s.connexion()
            c.sendall(f'GET /api/records/check?pipeline=base&index=0&path={JOUR}/{LONG} HTTP/1.1\r\n'
                      f'Host: 127.0.0.1\r\n{s.cookie()}\r\n'.encode())
            time.sleep(0.2)
        finally:
            r = s.arrete()
        controle('arrêt pendant un contrôle RINEX', r[0] == 0 and (LENT or r[1] < 10), r)
        if COMPTE['echecs']:
            print(s.journal()[-3000:])
        descripteurs(os.path.join(base, 'b'))
        neuve(os.path.join(base, 'c'))
    finally:
        shutil.rmtree(base, ignore_errors=True)
    print(f"Limites de la page : {COMPTE['controles']} contrôles, {COMPTE['echecs']} échecs")
    sys.exit(1 if COMPTE['echecs'] else 0)


main()

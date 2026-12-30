# SPDX-License-Identifier: AGPL-3.0-or-later
"""Essai de la résolution des noms, Station C seule (st_resolve.h) :

  1. serveur de noms muet : caster, entrée NTRIP ou TCP, hub, alertes et courriel désignés par leur
     nom, et adresse d'écoute donnée par un nom. La Station démarre aussitôt, le client local reçoit
     toujours ses trames, la page répond, chaque nom n'occupe qu'un fil, l'échec est dit avec sa cause
     (le serveur de noms), et la Station s'arrête aussitôt pendant une recherche ;
  2. arrêt juste après le démarrage, pendant que le diagnostic essaie trois casters aux noms muets ;
  3. nom à deux adresses, la première muette, la seconde bonne : caster, récepteur,
     hub et alerte sont joints ; la sortie locale écoute sur « localhost ».

  unshare -rnm python3 -I banc/noms.py <rtkc-station C>

À lancer dans un espace réseau et de montage privé : l'essai y pose son resolv.conf, son
nsswitch.conf et son serveur de noms (port 53) ; rien n'est changé sur la machine.
Code 0 si tout est conforme ; 1 sinon, avec la liste des écarts."""
import fcntl
import http.client
import json
import os
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

CBIN = sys.argv[1]
MUETS = ['caster1', 'caster2', 'entree', 'recepteur', 'hub', 'ntfy', 'courriel', 'ecoute']
DUREE = 34.0        # au moins deux tours d'essais : 10 s d'attente, recul, 10 s d'attente
TROU_MAX = 3.0      # le défaut donnait des trous de 10 à 20 s
LONGUEUR = 60
TETE = b'\xd3\x00' + bytes([LONGUEUR, 1074 >> 4, (1074 & 15) << 4])
FILS_MAX = 20       # boucle, une recherche par nom, contrôle du réseau et autres travaux
COMPTE = {'controles': 0, 'echecs': 0}


def controle(nom, ok, detail=''):
    COMPTE['controles'] += 1
    if not ok:
        COMPTE['echecs'] += 1
    print(('ok    ' if ok else 'ÉCHEC ') + nom + (f' : {detail}' if detail != '' else ''))


def prive(dossier):
    """Boucle locale allumée, puis fichiers du résolveur posés dans l'espace de montage privé."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    ifr = struct.pack('16sH', b'lo', 0)
    drapeaux = struct.unpack('16sH', fcntl.ioctl(s, 0x8913, ifr)[:18])[1]
    fcntl.ioctl(s, 0x8914, struct.pack('16sH', b'lo', drapeaux | 1))
    s.close()
    if len(socket.if_nameindex()) != 1:
        sys.exit('noms.py : à lancer par « unshare -rnm » (espace réseau privé)')
    # Deux serveurs : le système attend 20 s, la Station doit s'arrêter à 10 s.
    for nom, texte in (('resolv.conf', 'nameserver 127.0.0.1\nnameserver 127.0.0.2\n'),
                       ('nsswitch.conf', 'hosts: files dns\n')):
        with open(os.path.join(dossier, nom), 'w') as f:
            f.write(texte)
        subprocess.run(['mount', '--bind', os.path.join(dossier, nom), '/etc/' + nom], check=True)


class Dns(threading.Thread):
    """Répond pour double.essai.test (127.0.0.2 et 127.0.0.3) ; muet pour tout autre nom."""

    def __init__(self, adresse, vus):
        super().__init__(daemon=True)
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.bind((adresse, 53))
        self.vus = vus
        self.start()

    def run(self):
        while True:
            q, qui = self.s.recvfrom(1500)
            i, mots = 12, []
            while q[i]:
                mots.append(q[i + 1:i + 1 + q[i]].decode())
                i += 1 + q[i]
            nom, genre = '.'.join(mots), struct.unpack('>H', q[i + 1:i + 3])[0]
            self.vus.append(nom)
            if nom != 'double.essai.test':
                continue
            rep = [b'\xc0\x0c' + struct.pack('>HHIH', 1, 1, 60, 4) + bytes([127, 0, 0, k]) for k in (2, 3)]
            if genre != 1:
                rep = []
            self.s.sendto(q[:2] + b'\x81\x80' + struct.pack('>4H', 1, len(rep), 0, 0) + q[12:i + 5] + b''.join(rep), qui)


def trame():
    """MSM4 GPS (1074) de l'heure du moment, 4 satellites, bien formée."""
    tow = int(((time.time() + 18 - 315964800) % 604800) * 1000)
    b = format(1074, '012b') + format(1, '012b') + format(tow, '030b') + '0' * 19
    b += '1111' + '0' * 60 + '01' + '0' * 30 + '1111' + format(75, '08b') * 4
    b = b.ljust(LONGUEUR * 8, '0')
    h = b'\xd3' + LONGUEUR.to_bytes(2, 'big') + int(b, 2).to_bytes(LONGUEUR, 'big')
    c = 0
    for x in h:
        c ^= x << 16
        for _ in range(8):
            c <<= 1
            if c & 0x1000000:
                c ^= 0x1864CFB
    return h + c.to_bytes(3, 'big')


class Serveur(threading.Thread):
    """Serveur TCP local ; `servir(conn)` par connexion, octets reçus gardés."""

    def __init__(self, servir, adresse='127.0.0.1'):
        super().__init__(daemon=True)
        self.servir, self.recu, self.connexions = servir, b'', 0
        self.s = socket.create_server((adresse, 0))
        self.port = self.s.getsockname()[1]
        self.start()

    def run(self):
        while True:
            c, _ = self.s.accept()
            self.connexions += 1
            threading.Thread(target=self.un, args=(c,), daemon=True).start()

    def un(self, c):
        try:
            self.servir(self, c)
        except OSError:
            pass
        c.close()

    def muet_sur(self, adresse):
        """Même port sur `adresse`, file d'attente pleine : les demandes de connexion y restent sans réponse."""
        self.muet = socket.socket()
        self.muet.bind((adresse, self.port))
        self.muet.listen(0)
        self.bouchons = []
        for _ in range(8):
            b = socket.socket()
            b.settimeout(0.3)
            self.bouchons.append(b)
            try:
                b.connect((adresse, self.port))
            except TimeoutError:
                return
        sys.exit('noms.py : adresse muette impossible à simuler')


def recepteur(_, c):
    while True:
        c.sendall(trame())
        time.sleep(0.1)


def caster(s, c):
    while b'\r\n\r\n' not in s.recu:
        s.recu += c.recv(4096)
    c.sendall(b'ICY 200 OK\r\n\r\n')
    while x := c.recv(4096):
        s.recu += x


def tls(s, c):
    s.recu += c.recv(65536)     # début de la négociation : la connexion a abouti


def web(s, c):
    s.recu += c.recv(65536)
    c.sendall(b'HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}')


BASE = '''[station]
name = "Noms"
[api]
listen = "127.0.0.1:{port}"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "{recepteur}"
[[pipeline.output]]
kind = "tcp_server"
listen = "{hote}:{local}"
'''
NTRIP = '''[[pipeline.output]]
kind = "ntrip"
host = "{h}"
port = {p}
mountpoint = "{m}"
version = 1
password_file = "secrets/mdp"
'''
HUB = '''[[hub]]
url = "https://{h}"
token_file = "secrets/hub"
ca_file = "ac.pem"
'''


def port_libre():
    with socket.create_server(('127.0.0.1', 0)) as s:
        return s.getsockname()[1]


def demande(port, methode, chemin, corps=None, cookie=None):
    c = http.client.HTTPConnection('127.0.0.1', port, timeout=60)
    h = {'Origin': f'http://127.0.0.1:{port}', 'Content-Type': 'application/json'}
    if cookie:
        h['Cookie'] = cookie
    try:
        c.request(methode, chemin, body=corps, headers=h)
        r = c.getresponse()
        return r.status, r.getheader('set-cookie'), r.read()
    finally:
        c.close()


class Station:
    def __init__(self, racine, nom, port, config):
        debut = time.monotonic()
        self.dir, self.port = os.path.join(racine, nom), port
        os.makedirs(os.path.join(self.dir, 'secrets'), mode=0o700)
        with open(os.path.join(self.dir, 'station.toml'), 'w') as f:
            f.write(config)
        for secret, texte in (('mdp', 'secret-du-banc\n'), ('hub', 'st1.1.' + 'a' * 43 + '\n')):
            with open(os.path.join(self.dir, 'secrets', secret), 'w') as f:
                f.write(texte)
            os.chmod(f.name, 0o600)
        shutil.copy(os.path.join(racine, 'ac.pem'), self.dir)
        self.log = open(os.path.join(self.dir, 'station.log'), 'w')
        # Le visiteur du banc, sur 127.0.0.1, tient lieu d'un appareil du réseau local.
        self.p = subprocess.Popen([CBIN, '--config', os.path.join(self.dir, 'station.toml')],
                                  env={**os.environ, 'STATION_LOCAL_NETWORKS': '127.0.0.0/8'}, stdout=self.log,
                                  stderr=self.log, cwd=self.dir)
        for _ in range(600):
            if self.p.poll() is not None:
                self.journal()
                sys.exit(f'noms.py : la Station ne démarre pas (code {self.p.poll()})')
            try:
                socket.create_connection(('127.0.0.1', port), timeout=1).close()
                break
            except OSError:
                time.sleep(0.1)
        else:
            self.journal()
            sys.exit('noms.py : la Station ne répond pas')
        self.cookie = None
        t = time.monotonic()
        controle(f'{nom} : démarrage sans attendre les noms', t - debut < TROU_MAX, f'{t - debut:.1f} s')
        try:    # ses secrets existent déjà : le premier mot de passe demande d'en retaper un
            self.cookie = demande(port, 'POST', '/api/login/setup',
                                  b'{"password":"motdepasse-long","proof":"secret-du-banc"}')[1].split(';')[0]
        except OSError:
            pass
        controle(f'{nom} : mot de passe créé', self.cookie is not None, f'{time.monotonic() - t:.1f} s')

    def journal(self):
        with open(self.log.name, errors='replace') as f:
            print(f.read()[-4000:])

    def alerte(self):
        try:
            demande(self.port, 'POST', '/api/notify/test', b'{}', self.cookie)
        except OSError:
            pass    # l'essai le voit à l'alerte absente

    def etat(self):
        return json.loads(demande(self.port, 'GET', '/api/status')[2])

    def fils(self):
        return len(os.listdir(f'/proc/{self.p.pid}/task'))

    def arret(self):
        t = time.monotonic()
        self.p.send_signal(signal.SIGTERM)
        try:
            code = self.p.wait(timeout=60)
        except subprocess.TimeoutExpired:
            self.p.kill()
            code = 'tué'
        return code, time.monotonic() - t


def pages(st, fin, durees):
    while time.monotonic() < fin:
        t = time.monotonic()
        try:
            demande(st.port, 'GET', '/api/status')
        except OSError:
            pass
        durees.append(time.monotonic() - t)
        time.sleep(0.25)


def echec_dit(e):
    """Délai de la Station (10 s), ou refus du système (20 s) quand l'essai suivant attendait le même nom :
    la cause (le nom, pas le caster) est dite dans les deux cas."""
    return bool(e) and e.endswith(('failed to lookup address information: pas de réponse du serveur de noms en 10 s',
                                   'failed to lookup address information: Temporary failure in name resolution'))


def dns_muet(racine, dns):
    port, local, rec = port_libre(), port_libre(), Serveur(recepteur)
    c = BASE.format(port=port, hote='127.0.0.1', local=local, recepteur=f'127.0.0.1:{rec.port}')
    for n in ('caster1', 'caster2'):
        c += NTRIP.format(h=n + '.muet.test', p=2101, m=n.upper())
    c += '''[[pipeline]]
id = "autre"
[[pipeline.input]]
kind = "tcp"
address = "recepteur.muet.test:5015"
[[pipeline.output]]
kind = "tcp_server"
listen = "ecoute.muet.test:5016"
[[pipeline]]
id = "voisine"
[[pipeline.input]]
kind = "ntrip"
host = "entree.muet.test"
port = 2101
mountpoint = "VOISINE"
'''
    c += HUB.format(h='hub.muet.test') + '''[notify]
ntfy = "http://ntfy.muet.test/sujet"
email_to = "a@exemple.fr"
email_smtp = "smtp://courriel.muet.test:25"
email_from = "a@exemple.fr"
'''
    st = Station(racine, 'muet', port, c)
    debut = time.monotonic()
    durees, trous, coupures, fils, trames = [], [], 0, 0, 0
    w = threading.Thread(target=pages, args=(st, debut + DUREE, durees), daemon=True)
    w.start()
    threading.Thread(target=st.alerte, daemon=True).start()
    s, dernier = None, time.monotonic()
    while time.monotonic() < debut + DUREE:
        try:
            if not s:
                s = socket.create_connection(('127.0.0.1', local), timeout=1)
                s.settimeout(1)
            b = s.recv(65536)
            if not b:
                raise ConnectionResetError
        except TimeoutError:
            continue
        except OSError:
            coupures += 1
            s = None
            time.sleep(0.1)
            continue
        trames += b.count(TETE)
        t = time.monotonic()
        trous.append(t - dernier)
        dernier = t
        fils = max(fils, st.fils())
    trous.append(time.monotonic() - dernier)
    w.join(60)
    vus = {n.split('.')[0] for n in dns.vus}
    controle('DNS muet : chaque nom a bien été demandé', vus == set(MUETS), sorted(vus))
    controle('DNS muet : le client local reçoit sans trou', max(trous) < TROU_MAX and trames > DUREE * 5,
             f'{trames} trames, plus long trou {max(trous):.1f} s')
    controle('DNS muet : client local jamais coupé', coupures == 0, coupures)
    controle('DNS muet : la page répond', max(durees) < TROU_MAX, f'plus longue attente {max(durees):.1f} s')
    controle('DNS muet : les recherches ne s\'accumulent pas', fils <= FILS_MAX, f'{fils} fils')
    try:
        tout = st.etat()
    except OSError as e:
        controle('DNS muet : état de la Station lu', False, e)
        st.p.kill()
        return st
    etat = {p['id']: p for p in tout['pipelines']}
    casters = [o.get('last_error') for o in etat['base']['outputs'][1:]]
    entrees = [i.get('last_error') for k in ('autre', 'voisine') for i in etat[k]['inputs']]
    controle('DNS muet : échec dit pour les deux casters', all(map(echec_dit, casters)), casters)
    controle('DNS muet : échec dit pour les deux entrées', all(map(echec_dit, entrees)), entrees)
    # L'écoute est retentée 5 s après un échec : le second essai attend le même nom, comme les casters.
    ecoute = etat['autre']['outputs'][0]
    controle('DNS muet : échec dit pour l\'adresse d\'écoute',
             ecoute['state'] == 'error' and (ecoute.get('last_error') or '').startswith(
                 'écoute sur ecoute.muet.test:5016 : ') and echec_dit(ecoute['last_error']), ecoute)
    controle('DNS muet : échec dit pour le hub', (tout['hub']['last_error'] or '').startswith('network : '),
             tout['hub']['last_error'])
    with open(st.log.name, errors='replace') as f:
        alertes = [x for x in f if x.startswith('[alertes] échec')]
    controle('DNS muet : échec dit pour les alertes et le courriel',
             any('client error (Connect): ' in x and 'Connection error: ' in x for x in alertes), len(alertes))
    # Une recherche est en cours : elle n'est pas attendue.
    n = len(dns.vus)
    while len(dns.vus) == n and time.monotonic() < debut + DUREE + 60:
        time.sleep(0.05)
    code, duree = st.arret()
    controle('DNS muet : arrêt aussitôt, code 0', code == 0 and duree < TROU_MAX, f'code {code}, {duree:.1f} s')
    return st


def arret_tot(racine):
    """Au démarrage puis toutes les 60 s, le diagnostic essaie chaque caster dans un fil que l'arrêt attend."""
    port, rec = port_libre(), Serveur(recepteur)
    c = BASE.format(port=port, hote='127.0.0.1', local=port_libre(), recepteur=f'127.0.0.1:{rec.port}')
    for n in ('tot1', 'tot2', 'tot3'):
        c += NTRIP.format(h=n + '.muet.test', p=2101, m=n.upper())
    st = Station(racine, 'tôt', port, c)
    time.sleep(1)
    code, duree = st.arret()
    controle('arrêt juste après le démarrage : aussitôt, code 0', code == 0 and duree < TROU_MAX,
             f'code {code}, {duree:.1f} s')
    return st


def deux_adresses(racine):
    port, local = port_libre(), port_libre()
    # Même résolveur que la Station : la première adresse qu'il donne sera la muette.
    muette, bonne = [a[4][0] for a in socket.getaddrinfo('double.essai.test', 1, type=socket.SOCK_STREAM)]
    rec, cas, hub, ntfy = (Serveur(f, bonne) for f in (recepteur, caster, tls, web))
    for s in (rec, cas, hub, ntfy):
        s.muet_sur(muette)
    c = BASE.format(port=port, hote='localhost', local=local, recepteur=f'double.essai.test:{rec.port}')
    c += NTRIP.format(h='double.essai.test', p=cas.port, m='BASE')
    c += HUB.format(h=f'double.essai.test:{hub.port}')
    c += f'[notify]\nntfy = "http://double.essai.test:{ntfy.port}/sujet"\n'
    st = Station(racine, 'double', port, c)
    st.alerte()
    fin = time.monotonic() + 40
    while time.monotonic() < fin and not (cas.recu.count(TETE) > 5 and hub.recu and ntfy.recu):
        time.sleep(0.2)
    controle('deux adresses : récepteur TCP joint', rec.connexions > 0, rec.connexions)
    controle('deux adresses : caster joint, trames reçues', cas.recu.count(TETE) > 5, cas.recu.count(TETE))
    controle('deux adresses : hub joint', hub.recu.startswith(b'\x16\x03'), (hub.connexions, len(hub.recu)))
    controle('deux adresses : alerte reçue', ntfy.recu.startswith(b'POST /sujet '), len(ntfy.recu))
    try:
        with socket.create_connection(('localhost', local), timeout=5) as s:
            recu = s.recv(4096)
    except OSError as e:
        recu = str(e).encode()
    controle('deux adresses : sortie locale sur « localhost »', TETE in recu,
             len(recu) if TETE in recu else recu.decode(errors='replace'))
    code, _ = st.arret()
    controle('deux adresses : arrêt, code 0', code == 0, code)
    return st


def main():
    racine = tempfile.mkdtemp(prefix='station-noms-')
    try:
        prive(racine)
        dns = Dns('127.0.0.1', [])
        Dns('127.0.0.2', dns.vus)
        subprocess.run(['openssl', 'req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:prime256v1', '-nodes',
                        '-subj', '/CN=AC du banc', '-days', '2', '-keyout', os.path.join(racine, 'ac.cle'), '-out',
                        os.path.join(racine, 'ac.pem')], check=True, capture_output=True)
        for essai in (lambda: dns_muet(racine, dns), lambda: arret_tot(racine), lambda: deux_adresses(racine)):
            avant = COMPTE['echecs']
            st = essai()
            if COMPTE['echecs'] > avant:
                st.journal()
    finally:
        shutil.rmtree(racine, ignore_errors=True)
    print(f"Résolution des noms : {COMPTE['controles']} contrôles, {COMPTE['echecs']} échecs")
    sys.exit(1 if COMPTE['echecs'] else 0)


main()

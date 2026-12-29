"""Banc des alertes envoyées (lot A, tranche 2, `notify.rs`) : l'exécutable Rust et l'exécutable C,
chacun avec ses propres faux serveurs sur 127.0.0.1 (ntfy et webhook en HTTP, HTTPS à certificat
non reconnu sur 127.0.0.2, SMTP scénarisé), reçoivent la même configuration `[notify]` et les
mêmes demandes (`POST /api/notify/test`, `POST /api/login/forgot`). Sont comparés : les octets
reçus par chaque faux serveur (requêtes HTTP, conversations SMTP complètes), l'état des alertes
de `GET /api/settings` et le journal `notifications.jsonl`. Masqués (forme vérifiée) : dates,
en-tête Date du courriel, jeton du lien de réinitialisation, ports propres à chaque exécutable.
Écarts voulus, propres au C, vérifiés puis ramenés au Rust : le lien du courriel « mot de passe
oublié » mène à la page Vigie de connexion (lien_vigie) ; le nom du produit dans le titre des alertes
et le corps du courriel est « RTKC Station » (nom_produit) ; l'agent HTTP des requêtes est
« RTKCStation/0.1.0 » (agent_http).

Usage : python3 -I banc/alertes.py <rtkc-station Rust> <rtkc-station C> [préfixe C…]"""
import base64
import http.client
import importlib.util
import json
import quopri
import os
import re
import shutil
import signal
import socket
import ssl
import subprocess
import sys
import threading
import time

RUST, CBIN = sys.argv[1], sys.argv[2]
PREFIXE = sys.argv[3:]
RACINE = f'/tmp/essai-0/sr-alertes-{os.getpid():07d}'
COMPTE = {'comparaisons': 0, 'ecarts': 0}
CERT = None  # (certificat, clé) auto-signés, faits au démarrage


PORTS_RENDUS = set()


def port_libre(hote='127.0.0.1'):
    """Port libre sur l'adresse donnée, jamais rendu deux fois dans un même banc : le noyau peut redonner
    un port qu'il vient de rendre, et deux ports égaux font refuser la configuration d'une station
    (« port pris deux fois ») ou rendent vivant un port censé être mort (10/12/2026)."""
    while True:
        s = socket.socket()
        s.bind((hote, 0))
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
        print(f'ÉCART {nom}\n  Rust : {str(a)[:1500]}\n  C    : {str(b)[:1500]}')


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


# ---- faux serveur HTTP ------------------------------------------------------------------------

LONG = ('erreur détaillée « é » ' * 20).encode()
REPONSES = {
    'ok': b'HTTP/1.1 200 OK\r\ncontent-length: 2\r\nconnection: close\r\n\r\nok',
    'cree': b'HTTP/1.1 201 Created\r\ncontent-length: 0\r\nconnection: close\r\n\r\n',
    'refuse': b'HTTP/1.1 500 Oops\r\ncontent-length: 5\r\nconnection: close\r\n\r\nnon !',
    'long': b'HTTP/1.1 404 Not Found\r\ncontent-type: text/plain\r\ncontent-length: %d\r\nconnection: close\r\n\r\n%s'
            % (len(LONG), LONG),
    'vide': b'HTTP/1.1 503 Service Unavailable\r\ncontent-length: 0\r\nconnection: close\r\n\r\n',
    'blancs': b'HTTP/1.1 429 Too Many\r\ncontent-length: 12\r\nconnection: close\r\n\r\n \t trop \n  ',
    'morceaux': b'HTTP/1.1 502 Bad Gateway\r\ntransfer-encoding: chunked\r\nconnection: close\r\n\r\n'
                b'5\r\nmorce\r\n4;x=1\r\naux \r\n0\r\n\r\n',
    'redir': b'HTTP/1.1 302 Found\r\nlocation: http://ailleurs/\r\ncontent-length: 3\r\nconnection: close\r\n\r\nici',
    'version': b'HTTX/1.1 200 OK\r\ncontent-length: 0\r\n\r\n',
    'statut': b'HTTP/1.1 2x0 OK\r\ncontent-length: 0\r\n\r\n',
    'entete': b'HTTP/1.1 200 OK\r\nmauvais en-tete\r\n\r\n',
    'tronque': b'HTTP/1.1 500 X\r\ncontent-length: 100\r\nconnection: close\r\n\r\ncourt',
    'http10': 'HTTP/1.0 418 Teapot\r\n\r\nthéière'.encode(),
    'provisoire': b'HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 400 Bad Request\r\ncontent-length: 3\r\nconnection: close\r\n\r\nbad',
    'binaire': b'HTTP/1.1 500 X\r\ncontent-length: 6\r\nconnection: close\r\n\r\n\xff\xfe\xc3(ab',
    'sansraison': b'HTTP/1.1 500\r\ncontent-length: 1\r\nconnection: close\r\n\r\nz',
}


class FauxHTTP:
    """Serveur HTTP : chaque chemin suit son script (une réponse par requête reçue)."""

    def __init__(self, scripts, hote='127.0.0.1', tls=False):
        self.scripts = {k: list(v) for k, v in scripts.items()}
        self.recu = []
        self.l = socket.socket()
        self.l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.l.bind((hote, 0))
        self.l.listen(16)
        self.port = self.l.getsockname()[1]
        self.ctx = None
        if tls:
            self.ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            self.ctx.load_cert_chain(*CERT)
        threading.Thread(target=self.boucle, daemon=True).start()

    def boucle(self):
        while True:
            try:
                c, _ = self.l.accept()
            except OSError:
                return
            threading.Thread(target=self.client, args=(c,), daemon=True).start()

    def client(self, c):
        try:
            if self.ctx:
                try:
                    c = self.ctx.wrap_socket(c, server_side=True)
                except (ssl.SSLError, OSError):
                    c.close()
                    return
            c.settimeout(60)
            data = b''
            while True:
                x = c.recv(65536)
                if not x:
                    break
                data += x
                if b'\r\n\r\n' not in data:
                    continue
                tete, _, corps = data.partition(b'\r\n\r\n')
                n = 0
                for l in tete.split(b'\r\n')[1:]:
                    k, _, v = l.partition(b':')
                    if k.strip().lower() == b'content-length':
                        n = int(v)
                if len(corps) < n:
                    continue
                self.recu.append(data)
                chemin = tete.split(b' ')[1].decode(errors='replace').split('?')[0]
                script = self.scripts.get(chemin, ['ok'])
                quoi = script.pop(0) if len(script) > 1 else script[0]
                if quoi == 'ferme':
                    break
                if quoi == 'rst':
                    c.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, b'\x01\x00\x00\x00\x00\x00\x00\x00')
                    break
                if quoi == 'lent':
                    time.sleep(24)
                    break
                c.sendall(REPONSES[quoi])
                break
        except OSError:
            pass
        finally:
            try:
                c.close()
            except OSError:
                pass


# ---- faux serveur SMTP ------------------------------------------------------------------------

EHLO_STD = b'250-essai.local\r\n250-AUTH PLAIN LOGIN\r\n250 8BITMIME\r\n'


class FauxSMTP:
    """Serveur SMTP : une conduite par connexion (la dernière se répète)."""

    def __init__(self, conduites, hote='127.0.0.1', tls=False, implicite=False):
        self.conduites = list(conduites)
        self.implicite = implicite
        self.recu = []
        self.l = socket.socket()
        self.l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.l.bind((hote, 0))
        self.l.listen(16)
        self.port = self.l.getsockname()[1]
        self.ctx = None
        if tls:
            self.ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            self.ctx.load_cert_chain(*CERT)
        threading.Thread(target=self.boucle, daemon=True).start()

    def boucle(self):
        while True:
            try:
                c, _ = self.l.accept()
            except OSError:
                return
            k = self.conduites.pop(0) if len(self.conduites) > 1 else self.conduites[0]
            threading.Thread(target=self.client, args=(c, k), daemon=True).start()

    def client(self, c, k):
        conv = []
        try:
            if self.ctx and self.implicite:
                try:
                    c = self.ctx.wrap_socket(c, server_side=True)
                except (ssl.SSLError, OSError) as e:
                    conv.append(b'<tls refuse>')
                    raise OSError from e
            c.settimeout(30)
            f = c.makefile('rb')
            if k == 'accueil421':
                c.sendall(b'421 4.3.2 occup\xc3\xa9, r\xc3\xa9essayez\r\n')
                return
            if k == 'accueil_lf':
                c.sendall(b'220 essai\n')
                return
            c.sendall(b'220 essai ESMTP\r\n')
            data = False
            nrcpt = 0
            login = 0
            while True:
                line = f.readline()
                if not line:
                    break
                conv.append(line)
                u = line.upper()
                if data:
                    if line == b'.\r\n':
                        data = False
                        if k == 'coupe_data':
                            return
                        # lettre 0.11.24 : la réponse au contenu doit être de classe 2
                        c.sendall(b'354 encore\r\n' if k == 'fin354' else b'250 2.0.0 Ok: queued\r\n')
                    continue
                if login:
                    login += 1
                    c.sendall(b'334 UGFzc3dvcmQ6\r\n' if login == 2 else b'235 2.7.0 ok\r\n')
                    if login == 3:
                        login = 0
                    continue
                if u.startswith(b'EHLO'):
                    if k == 'ehlo_blanc':
                        c.sendall(b'250-essai\r\n250-  \r\n250 8BITMIME\r\n')
                    elif k == 'sans_auth':
                        c.sendall(b'250-essai\r\n250 8BITMIME\r\n')
                    elif k == 'login':
                        c.sendall(b'250-essai\r\n250 AUTH LOGIN\r\n')
                    elif k in ('starttls', 'injecte'):
                        c.sendall(b'250-essai\r\n250-STARTTLS\r\n250 8BITMIME\r\n')
                    elif k == 'starttls_min':
                        # lettre 0.11.26 : mot-clé lu sans tenir compte de la casse
                        c.sendall(b'250-essai\r\n250-starttls\r\n250 8BITMIME\r\n')
                    elif k == 'charabia':
                        c.sendall(b'xyz\r\n')
                    elif k == 'melange':
                        c.sendall(b'250-essai\r\n251 autre\r\n')
                    elif k == 'multiligne':
                        c.sendall(b'250-essai.local salue\r\n250-SIZE 100\r\n250-AUTH  PLAIN\r\n250 8BITMIME\r\n')
                    # lettre 0.11.24 : plus de borne de 1000 octets par ligne (réponse bornée à
                    # 100 000), LF nu dans une ligne, UTF-8 vérifié ligne à ligne, flux coupé.
                    elif k == 'ligne_longue':
                        c.sendall(b'250-essai\r\n250-X' + b'x' * 3000 + b'\r\n250-AUTH PLAIN\r\n250 8BITMIME\r\n')
                    elif k == 'lf_nu':
                        c.sendall(b'250-essai\n250-AUTH PLAIN\r\n250 8BITMIME\r\n')
                    elif k == 'utf8':
                        c.sendall(b'250-essai\r\n250-\xff\r\n250 8BITMIME\r\n')
                    elif k == 'trop_grand':
                        c.sendall(b'250-a\r\n' * 15000 + b'250 b\r\n')
                    elif k == 'coupe_ligne':
                        c.sendall(b'250-essai\r\n250 8BIT')
                        return
                    else:
                        c.sendall(EHLO_STD)
                elif u.startswith(b'STARTTLS'):
                    # lettre 0.11.24 : rien ne doit suivre la réponse avant la poignée de main
                    c.sendall(b'220 2.0.0 pret\r\n250 injecte\r\n' if k == 'injecte' else b'220 2.0.0 pret\r\n')
                    try:
                        c = self.ctx.wrap_socket(c, server_side=True)
                    except (ssl.SSLError, OSError):
                        conv.append(b'<tls refuse>')
                        return
                    f = c.makefile('rb')
                elif u.startswith(b'AUTH LOGIN'):
                    login = 1
                    c.sendall(b'334 VXNlcm5hbWU6\r\n')
                elif u.startswith(b'AUTH'):
                    if k == 'auth535':
                        c.sendall(b'535 5.7.8 Authentication credentials invalid\r\n')
                    else:
                        c.sendall(b'235 2.7.0 Authentication successful\r\n')
                elif u.startswith(b'MAIL'):
                    c.sendall(b'250\r\n' if k == 'sans_texte' else b'250 2.1.0 Ok\r\n')
                elif u.startswith(b'RCPT'):
                    nrcpt += 1
                    if k == 'rcpt550' and nrcpt == 2:
                        c.sendall(b'550-5.1.1 <aide@exemple.fr>: Recipient address rejected:\r\n'
                                  b'550 5.1.1 User unknown in virtual mailbox table\r\n')
                    elif k == 'rcpt452':
                        c.sendall(b'452 4.5.3 Too many recipients\r\n')
                    else:
                        c.sendall(b'250\r\n' if k == 'sans_texte' else b'250 2.1.5 Ok\r\n')
                elif u.startswith(b'DATA'):
                    if k == 'data250':
                        # lettre 0.11.24 : la réponse à DATA doit être de classe 3
                        c.sendall(b'250 2.0.0 Ok\r\n')
                        continue
                    data = True
                    c.sendall(b'354 End data with <CR><LF>.<CR><LF>\r\n')
                elif u.startswith(b'QUIT'):
                    c.sendall(b'221 2.0.0 Bye\r\n')
                    break
                else:
                    c.sendall(b'502 5.5.2 Error: command not recognized\r\n')
        except OSError:
            pass
        finally:
            self.recu.append(b''.join(conv))
            try:
                c.close()
            except OSError:
                pass


# ---- stations ---------------------------------------------------------------------------------

BASE = '''[station]
name = "Banc é"

[api]
listen = "127.0.0.1:{port}"

[[pipeline]]
id = "base"
enabled = false

[[pipeline.input]]
kind = "file"
path = "/dev/null"

[notify]
{notify}
'''


def lancer(binaire, dossier, port, prefixe):
    env = dict(os.environ)
    env['RUST_LOG'] = 'warn'
    # Les visiteurs du banc, sur 127.0.0.1, tiennent lieu d'appareils du réseau local.
    env['STATION_LOCAL_NETWORKS'] = '127.0.0.0/8'
    env.pop('STATION_ALLOWED_HOSTS', None)
    log = open(os.path.join(dossier, 'station.log'), 'w')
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
    with open(log.name, errors='replace') as f:
        print(f.read()[-3000:])
    raise SystemExit(f'{binaire} ne répond pas sur {port} (code {p.poll()})')


def requete(port, methode, chemin, corps=None, entetes=None):
    c = http.client.HTTPConnection('127.0.0.1', port, timeout=30)
    h = {'Host': f'127.0.0.1:{port}', 'Origin': f'http://127.0.0.1:{port}', 'Content-Type': 'application/json'}
    h.update(entetes or {})
    try:
        c.request(methode, chemin, body=corps, headers=h)
        r = c.getresponse()
        return r.status, r.getheaders(), r.read()
    finally:
        c.close()


class Station:
    def __init__(self, nom, binaire, prefixe, notify, fichiers, serveurs):
        self.nom = nom
        self.dir = os.path.join(RACINE, nom)
        os.makedirs(os.path.join(self.dir, 'secrets'), mode=0o700)
        self.port = port_libre()
        self.serveurs = serveurs
        subst = {k: s.port for k, s in serveurs.items()}
        subst['ferme'] = port_libre()
        with open(os.path.join(self.dir, 'station.toml'), 'w') as f:
            f.write(BASE.format(port=self.port, notify=notify.format(**subst)))
        for chemin, contenu in fichiers.items():
            p = os.path.join(self.dir, chemin)
            if contenu is None:
                os.makedirs(p, exist_ok=True)
            else:
                with open(p, 'w') as f:
                    f.write(contenu)
                os.chmod(p, 0o600)
        self.ports = sorted({str(v) for v in subst.values()} | {str(self.port)}, key=len, reverse=True)
        self.proc = lancer(binaire, self.dir, self.port, prefixe)
        # Une adresse ntfy ou de webhook déjà réglée est à retaper (la Station Rust ignore ce champ).
        adresse = re.search(r'^(?:ntfy|webhook) = "([^"]+)"', notify.format(**subst), re.M)
        choix = {'password': 'motdepasse-long', **({'proof': adresse[1]} if adresse else {})}
        s, h, _ = requete(self.port, 'POST', '/api/login/setup', json.dumps(choix).encode())
        self.cookie = [v for k, v in h if k.lower() == 'set-cookie'][0].split(';')[0]

    def etat(self):
        _, _, b = requete(self.port, 'GET', '/api/settings', None, {'Cookie': self.cookie})
        return json.loads(b)['notify']

    def arret(self):
        self.proc.send_signal(signal.SIGTERM)
        try:
            self.proc.wait(timeout=20)
        except subprocess.TimeoutExpired:
            self.proc.kill()

    def masquer(self, b):
        if isinstance(b, str):
            b = b.encode()
        for p in self.ports:
            # port entier seulement, jamais un morceau d'un nombre plus long (garde des chiffres des deux côtés)
            b = re.sub(rb'(?<![0-9])(?<![0-9]\.)' + p.encode() + rb'(?![0-9])(?!\.[0-9])', b'<port>', b)
        return b


DATE_MAIL = re.compile(rb'Date: [A-Z][a-z]{2}, \d\d [A-Z][a-z]{2} \d{4} \d\d:\d\d:\d\d \+0000\r\n')
HEURE = re.compile(rb'\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ')
JETON_QP = re.compile(rb'reinitialiser=3D((?:[0-9a-f]|=\r\n){48,60})')


def masque_octets(st, b):
    b = st.masquer(b)
    b = DATE_MAIL.sub(b'Date: <date>\r\n', b)
    b = HEURE.sub(b'<heure>', b)
    b = JETON_QP.sub(lambda m: b'reinitialiser=3D' + re.sub(rb'[0-9a-f]', b'x', m.group(1)), b)
    return b


LIEN_RUST = b'/#reinitialiser='
LIEN_VIGIE = b'/vigie/connexion.html#reinitialiser='


def corps_qp(conv):
    """Conversation SMTP → (avant le contenu, en-têtes, corps décodé, après), ou None."""
    i = conv.find(b'DATA\r\n')
    if i < 0:
        return None
    i += len(b'DATA\r\n')
    j = conv.find(b'\r\n.\r\n', i)
    k = conv.find(b'\r\n\r\n', i)
    if j < 0 or k < 0 or k > j:
        return None
    corps = conv[k + 4:j + 2]
    return conv[:i], conv[i:k + 4], quopri.decodestring(corps), conv[j + 2:], corps


def lien_vigie(nom, a, b, brut):
    """Écart voulu, propre au C (16/12/2026) : le lien du courriel « mot
    de passe oublié » mène à la page Vigie de connexion (`/vigie/connexion.html#reinitialiser=`),
    qui prend le jeton, et non à l'ancienne interface (`/#reinitialiser=` du Rust). Vérifié ici sur
    le courriel du C (lien Vigie une fois, aucun lien vers l'ancienne interface, lignes du corps en
    quoted-printable de 76 caractères au plus, lus avant le masquage des ports), puis ramené au Rust : en-têtes et conversation
    comparés octet pour octet, corps comparé décodé (le lien plus long déplace les coupures de
    lignes du quoted-printable). Les autres courriels restent comparés octet pour octet."""
    if b'reinitialiser=3D' not in b:
        return a, b
    ca, cb, cbrut = corps_qp(a), corps_qp(b), corps_qp(brut)
    comparer(f'{nom} : courriel de réinitialisation lisible (Rust, C)', True, None not in (ca, cb, cbrut))
    if None in (ca, cb, cbrut):
        return a, b
    comparer(f'{nom} : lien vers la page Vigie de connexion (C)', (1, 0),
             (cb[2].count(LIEN_VIGIE), cb[2].replace(LIEN_VIGIE, b'').count(LIEN_RUST)))
    comparer(f'{nom} : corps quoted-printable, 76 caractères au plus par ligne (C)', True,
             all(len(l) <= 76 for l in cbrut[4].split(b'\r\n')))
    return (ca[0], ca[1], ca[2], ca[3]), (cb[0], cb[1], cb[2].replace(LIEN_VIGIE, LIEN_RUST), cb[3])


# Nom du produit (règle du nom servi, 17/12/2026) : le programme unique dit « RTKC Station » dans
# le titre des alertes (ntfy, webhook, objet et corps du courriel) et la signature du courriel, là où
# le Rust dit « Station de RTK Community ». Seul endroit où cet écart est admis dans ce banc.
NOM_RUST, NOM_C = 'Station de RTK Community', 'RTKC Station'
MOT_2047 = re.compile(r'=\?utf-8\?([bBqQ])\?([^?]*)\?=')


def decode_2047(v):
    """En-tête replié (RFC 5322) et mots codés (RFC 2047, utf-8) → texte : le repli ôte le CRLF et
    garde le blanc qui suit ; le blanc entre deux mots codés voisins est ignoré (RFC 2047, § 6.2).
    Rend None si un mot codé est illisible."""
    v = v.replace('\r\n', '')
    morceaux, fin = [], 0
    for m in MOT_2047.finditer(v):
        entre = v[fin:m.start()]
        if not (morceaux and morceaux[-1][0] == 'mot' and entre.strip(' \t') == ''):
            morceaux.append(('texte', entre))
        try:
            if m.group(1) in 'bB':
                t = base64.b64decode(m.group(2), validate=True).decode()
            else:
                t = quopri.decodestring(m.group(2).replace('_', ' ').encode(), header=True).decode()
        except (ValueError, UnicodeDecodeError):
            return None
        morceaux.append(('mot', t))
        fin = m.end()
    morceaux.append(('texte', v[fin:]))
    return ''.join(t for _, t in morceaux)


def sujet(entetes):
    """En-têtes du courriel → (en-têtes avec l'objet remplacé par <objet>, objet décodé, lignes
    brutes de l'objet), ou None."""
    m = re.search(rb'(?m)^Subject: ((?:[^\r]*)(?:\r\n[ \t][^\r]*)*)\r\n', entetes)
    if not m:
        return None
    try:
        d = decode_2047(m.group(1).decode('ascii'))
    except UnicodeDecodeError:
        return None
    if d is None:
        return None
    return entetes[:m.start(1)] + b'<objet>' + entetes[m.end(1):], d, m.group(0).split(b'\r\n')[:-1]


def nom_produit(a, b, brut):
    """Rend (a', b', contrôles) : a' et b' à comparer octet pour octet, contrôles = liste de
    (nom, attendu, obtenu). Requête HTTP : l'ancien nom (UTF-8) du Rust est remplacé par le nouveau
    et la longueur du corps remise à jour ; tout le reste est comparé tel quel. Courriel : objet
    (RFC 2047) et corps (quoted-printable) comparés décodés, l'ancien nom du Rust remplacé ; le reste
    de la conversation et des en-têtes octet pour octet ; côté C, lignes de 78 caractères au plus pour
    l'objet et de 76 au plus pour le corps (lus avant le masquage des ports). Contrôles : le Rust dit
    exactement l'ancien nom (jamais le nouveau), le C exactement le nouveau (jamais l'ancien), autant de
    fois l'un que l'autre. Rien n'est changé si le Rust ne contient pas l'ancien nom."""
    vieux, neuf = NOM_RUST.encode(), NOM_C.encode()
    if b'DATA\r\n' not in a:
        if vieux not in a:
            return a, b, []
        n = a.count(vieux)
        ctl = [('nom du produit (Rust, ancien ; C, nouveau)', (n, 0, n, 0), (n, a.count(neuf), b.count(neuf), b.count(vieux)))]
        tete, sep, corps = a.partition(b'\r\n\r\n')
        # Longueur annoncée du corps décalée de la différence des deux noms (le corps est déjà masqué :
        # sa longueur n'est plus celle qui a été envoyée).
        d = (len(neuf) - len(vieux)) * corps.count(vieux)
        if sep and d:
            tete = re.sub(rb'(?im)^(content-length: )(\d+)\r?$', lambda m: m.group(1) + str(int(m.group(2)) + d).encode(), tete)
        return tete.replace(vieux, neuf) + sep + corps.replace(vieux, neuf), b, ctl
    ca, cb, cbrut = corps_qp(a), corps_qp(b), corps_qp(brut)
    if None in (ca, cb, cbrut):
        return a, b, []
    sa, sb, sbrut = sujet(ca[1]), sujet(cb[1]), sujet(cbrut[1])
    if None in (sa, sb, sbrut):
        return a, b, [('objet du courriel lisible (Rust, C)', True, False)]
    try:
        ta, tb = sa[1] + '\n' + ca[2].decode(), sb[1] + '\n' + cb[2].decode()
    except UnicodeDecodeError:
        return a, b, [('courriel en UTF-8 (Rust, C)', True, False)]
    if NOM_RUST not in ta:
        return a, b, []
    n = ta.count(NOM_RUST)
    ctl = [('nom du produit (Rust, ancien ; C, nouveau)', (n, 0, n, 0), (n, ta.count(NOM_C), tb.count(NOM_C), tb.count(NOM_RUST))),
           ('objet en lignes de 78 caractères au plus (C)', True, all(len(l) <= 78 for l in sbrut[2])),
           ('corps quoted-printable, 76 caractères au plus par ligne (C)', True, all(len(l) <= 76 for l in cbrut[4].split(b'\r\n')))]
    ra = (ca[0], sa[0], sa[1].replace(NOM_RUST, NOM_C), ca[2].decode().replace(NOM_RUST, NOM_C), ca[3])
    rb = (cb[0], sb[0], sb[1], cb[2].decode(), cb[3])
    return ra, rb, ctl


AGENT_RUST, AGENT_C = b'user-agent: RtkcStation/0.1.0\r\n', b'user-agent: RTKCStation/0.1.0\r\n'


def agent_http(a, b):
    """Écart voulu du programme unique (décision du 17/12/2026 : tout renommer) : l'agent HTTP des
    requêtes sortantes est « RTKCStation/0.1.0 » en C, « RtkcStation/0.1.0 » dans le Rust.
    Rend (a, b', contrôles) : seulement pour une requête HTTP (pas une conversation SMTP) dont l'en-tête
    du Rust porte l'ancien agent. Contrôles : le Rust a exactement l'ancien agent, jamais le nouveau ;
    le C exactement le nouveau, jamais l'ancien, autant de fois (une fois par requête). L'agent du C est
    alors ramené à celui du Rust, et tout le reste est comparé octet pour octet."""
    if not isinstance(a, bytes) or not isinstance(b, bytes) or b'DATA\r\n' in a:
        return a, b, []
    ta, ta_sep, _ = a.partition(b'\r\n\r\n')
    tb, tb_sep, corps_b = b.partition(b'\r\n\r\n')
    ta, tb = ta + b'\r\n', tb + b'\r\n'
    if AGENT_RUST not in ta:
        return a, b, []
    ctl = [('agent HTTP (Rust, ancien ; C, nouveau)', (1, 0, 1, 0),
            (ta.count(AGENT_RUST), ta.count(AGENT_C), tb.count(AGENT_C), tb.count(AGENT_RUST)))]
    return a, tb[:-2].replace(AGENT_C, AGENT_RUST) + tb_sep + corps_b, ctl


def essai_agent_http():
    """L'outil de l'écart de l'agent : un vrai couple ramené à l'égalité ; contre-épreuves en écart :
    un C qui garde l'ancien agent, un C sans agent, un C qui change autre chose, un C avec deux agents."""
    def req(agent, x=b''):
        return b'POST /hook HTTP/1.1\r\naccept: */*\r\n' + agent + b'host: h\r\ncontent-length: 2\r\n\r\n{}' + x
    r = req(AGENT_RUST)
    cas = [('vrai couple', req(AGENT_C), True), ('C avec l\'ancien agent', r, False), ('C sans agent', req(b''), False),
           ('C qui change le corps', req(AGENT_C, b'!'), False), ('C avec deux agents', req(AGENT_C + AGENT_C), False)]
    with JUGE.auto_essai('agent_http'):
        for nom, c, attendu in cas:
            x, y, ctl = agent_http(r, c)
            comparer(f'essai agent_http : {nom}', attendu, x == y and bool(ctl) and all(k[1] == k[2] for k in ctl))
        smtp = b'EHLO x\r\nDATA\r\n' + AGENT_RUST + b'\r\n.\r\n'
        comparer('essai agent_http : conversation SMTP laissée telle quelle', (smtp, b'z', []), agent_http(smtp, b'z'))


def essai_nom_produit():
    """L'outil de l'écart du nom : ramène un vrai couple (même requête, même courriel, seul le nom
    change) à l'égalité, et laisse voir (contre-épreuve) un C qui garderait l'ancien nom, un C qui
    changerait autre chose, un C dont le nom manquerait une fois."""
    def http(nom, corps=b''):
        t = '{"title":"%s Banc é","x":1}' % nom
        c = t.encode() + corps
        return b'POST /hook HTTP/1.1\r\ntitle: ' + f'{nom} Banc é'.encode() + b'\r\ncontent-length: ' + str(len(c)).encode() + b'\r\n\r\n' + c

    def mel(objet, corps):
        return (b'EHLO x\r\nDATA\r\nFrom: a@localhost\r\nSubject: ' + objet + b'\r\nTo: c@localhost\r\n\r\n' + corps + b'\r\n.\r\nQUIT\r\n')
    # Le nom est tiré de NOM_RUST et NOM_C (jamais écrit déjà encodé) : la table de marque du dépôt
    # exporté change ces deux chaînes ensemble avec celles que dit le programme Rust, alors qu'elle ne
    # voit pas un texte encodé (RFC 2047, quoted-printable).
    def mot_2047(t):
        return b'=?utf-8?b?' + base64.b64encode(t.encode()) + b'?='

    def qp(t):
        return ''.join(f'={o:02X}' if o > 126 or o == 61 else chr(o) for o in t.encode()).encode()
    prem, _, reste = NOM_RUST.partition(' ')
    r_mel = mel(mot_2047(prem) + b' ' + reste.encode() + b' Banc =?utf-8?b?w6kg4oCU?=\r\n [essai] x',
                qp(NOM_RUST) + b' Banc\r\n\r\nEnvoy=C3=A9 par ' + qp(NOM_RUST) + b'.')
    c_mel = mel(NOM_C.encode() + b' Banc =?utf-8?b?w6kg4oCU?= [essai]\r\n x',
                NOM_C.encode() + b' Banc\r\n\r\nEnvoy=C3=A9 par ' + NOM_C.encode() + b'.')
    cas = [('requête, vrai couple', http(NOM_RUST), http(NOM_C), True),
           ('courriel, vrai couple', r_mel, c_mel, True),
           ('requête, C avec l\'ancien nom', http(NOM_RUST), http(NOM_RUST), False),
           ('requête, C qui change autre chose', http(NOM_RUST), http(NOM_C, b'!'), False),
           ('courriel, C avec l\'ancien nom', r_mel, r_mel, False),
           ('courriel, C sans la signature', r_mel, c_mel.replace(b'par ' + NOM_C.encode(), b'par la Station'), False),
           ('courriel, C qui change un autre en-tête', r_mel, c_mel.replace(b'To: c@localhost', b'To: d@localhost'), False),
           ('sans nom : rien de changé', b'POST / HTTP/1.1\r\n\r\n', b'POST / HTTP/1.1\r\n\r\n', True)]
    with JUGE.auto_essai('nom_produit'):
        for nom, a, b, attendu in cas:
            x, y, ctl = nom_produit(a, b, b)
            comparer(f'essai nom_produit : {nom}', attendu, x == y and all(c[1] == c[2] for c in ctl))


def masque_etat(st, v):
    v = json.loads(st.masquer(json.dumps(v, ensure_ascii=False)).decode())
    if v.get('last_sent'):
        v['last_sent']['at_utc'] = len(v['last_sent']['at_utc'])
    return v


def journal(st):
    p = os.path.join(st.dir, 'notifications.jsonl')
    if not os.path.isfile(p):
        return None
    out = []
    with open(p, 'rb') as f:
        for l in f.read().splitlines():
            e = json.loads(masque_octets(st, l))
            out.append(e)
    return out


def attendre(stations, total, delai=60):
    fin = time.time() + delai
    while time.time() < fin:
        if all(s.etat()['sent'] + s.etat()['failed'] >= total for s in stations):
            return
        time.sleep(0.2)


def recu_ecarts(nom, cle, k, x, y, brut, cmp):
    """Écarts voulus d'une requête ou d'un courriel reçu par un faux serveur (agent HTTP, nom du
    produit, lien Vigie du courriel « mot de passe oublié ») : outil du banc, rend le couple (Rust, C)
    à comparer au point « reçu par … n° k ». Rust contre C : appliqué à (Rust, C) ; au rejeu figé, au
    relevé du Rust de la référence et au C (tools/banc_gel.py, ecart). brut : ce que le C a envoyé,
    avant le masquage des ports (longueur des lignes)."""
    comparer = cmp
    x, y, ctl_agent = agent_http(x, y)
    for c in ctl_agent:
        comparer(f'{nom} : reçu par {cle} n° {k} : {c[0]}', c[1], c[2])
    x2, y2, ctl = nom_produit(x, y, brut)
    for c in ctl:
        comparer(f'{nom} : reçu par {cle} n° {k} : {c[0]}', c[1], c[2])
    if ctl:
        x, y = x2, y2
        # Courriel « mot de passe oublié » : les deux écarts à la fois (nom, puis lien Vigie,
        # vérifié comme dans lien_vigie sur le corps décodé).
        if isinstance(y, tuple) and 'reinitialiser=' in y[3]:
            lv, lr = LIEN_VIGIE.decode(), LIEN_RUST.decode()
            comparer(f'{nom} : reçu par {cle} n° {k} : lien vers la page Vigie de connexion (C)', (1, 0),
                     (y[3].count(lv), y[3].replace(lv, '').count(lr)))
            y = y[:3] + (y[3].replace(lv, lr),) + y[4:]
    else:
        x, y = lien_vigie(f'{nom} : reçu par {cle} n° {k}', x, y, brut)
    return x, y


# Seuls ces quatre points de la référence contiennent des adresses de destination dans
# des erreurs d'envoi. Le nombre d'occurrences et la destination de chaque canal sont vérifiés.
ADRESSES = {
    'principal : journal': {'ntfy': 5, 'webhook': 1},
    'erreurs : état': {'webhook': 1},
    'login-tls : état': {'ntfy': 1, 'webhook': 1},
    'login-tls : journal': {'ntfy': 1, 'webhook': 1},
}


def sans_adresses(point, notify, rust, c, cmp):
    """Écarter du seul attendu Rust les URL et les corps HTTP après contrôle exact.
    Les canaux, statuts et erreurs du C sont comparés sans modification."""
    adresses = dict(re.findall(r'^(ntfy|webhook) = "([^"]+)"', notify, re.M))
    compte = {canal: 0 for canal in ADRESSES[point]}

    # Le banc connaît les réponses synthétiques exactes dans leur ordre d'émission.
    long = LONG.decode()[:160]
    corps = [
        ('ntfy', 500, 'non !'), ('ntfy', 404, long), ('webhook', 502, 'morceaux'),
        ('ntfy', 503, ''), ('webhook', 500, 'non !'), ('ntfy', 429, ''),
        ('ntfy', 502, 'morceaux'), ('webhook', 418, 'théière'), ('ntfy', 302, 'ici'),
        ('ntfy', 500, ''), ('ntfy', 418, 'théière'), ('webhook', 404, long),
        ('ntfy', 400, 'bad'), ('ntfy', 500, '\ufffd\ufffd\ufffd(ab'), ('ntfy', 500, 'z'), ('webhook', 503, ''),
    ] if point == 'principal : journal' else []
    recus = []

    def erreur(texte):
        statut = re.fullmatch(r'((?:ntfy|webhook) : HTTP [0-9]{3}) (.*)', texte, re.S)
        if statut:
            recus.append(texte)
            return statut[1]
        for canal in compte:
            adresse = re.sub(r'\{\w+\}', '<port>', adresses[canal])
            debut = f'{canal}: error sending request'
            avec = f'{debut} for url ({adresse}):'
            compte[canal] += texte.count(avec)
            texte = texte.replace(avec, debut + ':')
        return texte

    if point.endswith(' : état'):
        attendu = dict(rust, last_error=erreur(rust['last_error']))
    else:
        attendu = [dict(ligne, errors=[erreur(e) for e in ligne['errors']]) for ligne in rust]
    cmp(point + ' : adresses dans les erreurs Rust', ADRESSES[point], compte)
    if corps or recus:
        cmp(point + ' : réponses HTTP du Rust', [f'{canal} : HTTP {code} {texte}' for canal, code, texte in corps], recus)
    return attendu, c


def comparer_envoi(point, notify, rust, c):
    if point not in ADRESSES:
        comparer(point, rust, c)
        return
    JUGE.ecart('adresses absentes des erreurs d’envoi',
               lambda r, v, cmp: sans_adresses(point, notify, r, v, cmp),
               point, rust, c, comparer)


def scenario(nom, notify, fichiers, fabrique, n_essais, oubli=False, attente=60, apres=None):
    """fabrique() rend les faux serveurs d'une station ; chaque station a les siens."""
    paire = []
    for qui, binaire, prefixe in (('r', RUST, []), ('c', CBIN, PREFIXE)):
        paire.append(Station(f'{nom}-{qui}', binaire, prefixe, notify, fichiers, fabrique()))
    try:
        for k in range(n_essais):
            for s in paire:
                st, _, b = requete(s.port, 'POST', '/api/notify/test', b'{}', {'Cookie': s.cookie})
                if st != 202:
                    print(f'{nom} : essai refusé {st} {b[:200]}')
            attendre(paire, k + 1, attente)
        if oubli:
            for s in paire:
                requete(s.port, 'POST', '/api/login/forgot', b'{}')
            time.sleep(3)
        if apres:
            apres(paire)
        comparer_envoi(f'{nom} : état', notify, masque_etat(paire[0], paire[0].etat()),
                       masque_etat(paire[1], paire[1].etat()))
    finally:
        for s in paire:
            s.arret()
    comparer_envoi(f'{nom} : journal', notify, journal(paire[0]), journal(paire[1]))
    for cle in paire[0].serveurs:
        a = [masque_octets(paire[0], x) for x in paire[0].serveurs[cle].recu]
        b = [masque_octets(paire[1], x) for x in paire[1].serveurs[cle].recu]
        comparer(f'{nom} : nombre reçu par {cle}', len(a), len(b))
        for k, (x, y) in enumerate(zip(a, b)):
            # écarts voulus (au rejeu figé : jugés contre le relevé du Rust de la référence)
            JUGE.ecart('nom du produit, agent HTTP et lien Vigie',
                       lambda r, c, cmp, cle=cle, k=k: recu_ecarts(nom, cle, k, r, c, paire[1].serveurs[cle].recu[k], cmp),
                       f'{nom} : reçu par {cle} n° {k}', x, y, comparer)


def certificat():
    global CERT
    c, k = os.path.join(RACINE, 'cert.pem'), os.path.join(RACINE, 'cle.pem')
    subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', k, '-out', c, '-days', '2',
                    '-subj', '/CN=127.0.0.2', '-addext', 'subjectAltName=IP:127.0.0.2', '-addext',
                    'basicConstraints=critical,CA:FALSE'], check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    CERT = (c, k)


SCRIPT_NTFY = ['ok', 'refuse', 'long', 'vide', 'blancs', 'morceaux', 'redir', 'version', 'statut', 'entete', 'tronque',
               'http10', 'provisoire', 'binaire', 'sansraison', 'ferme', 'rst', 'cree']
SCRIPT_HOOK = ['cree', 'ok', 'morceaux', 'refuse', 'ok', 'http10', 'ok', 'ok', 'ferme', 'ok', 'ok', 'long', 'ok', 'ok',
               'vide', 'ok', 'ok', 'ok']
SCRIPT_SMTP = ['normal', 'rcpt550', 'accueil421', 'charabia', 'melange', 'coupe_data', 'auth535', 'multiligne',
               'rcpt452', 'sans_auth', 'accueil_lf', 'data250', 'fin354', 'ligne_longue', 'sans_texte', 'lf_nu', 'utf8',
               'normal']



def essai_port_entier():
    """Le port d'essai n'est remplacé que s'il est un nombre entier à lui seul : jamais un morceau
    d'un nombre plus long (port 44073 tiré dans la CI de #315, au milieu de 18446744073709551615 dans
    la réponse « sortie … inconnue » de la Station C : faux écart)."""
    class Faux:
        ports = ['44073']
    comparer('masquer : port 44073 dans 18446744073709551615', b'sortie 18446744073709551615 inconnue, 127.0.0.1:<port>', Station.masquer(Faux(), b'sortie 18446744073709551615 inconnue, 127.0.0.1:44073'))


def main():
    essai_port_entier()
    essai_nom_produit()
    essai_agent_http()
    essai_port_libre()
    os.makedirs(RACINE)
    try:
        certificat()
        jetons = {'secrets/ntfy': 'tk_secret\n', 'secrets/hook': '  wh_secret \n'}
        # 1. Canaux HTTP et courriel, réponses variées des serveurs (une par essai), puis le
        # courriel « mot de passe oublié ».
        scenario('principal', '''ntfy = "http://127.0.0.1:{h}/sujet"
ntfy_token_file = "secrets/ntfy"
webhook = "http://127.0.0.1:{h}/hook?x=1&y=%41"
webhook_token_file = "secrets/hook"
email_to = "proprio@exemple.fr, aide@exemple.fr"
email_smtp = "smtp://127.0.0.1:{s}"
email_user = "base@exemple.fr"
min_level = "critical"
''', jetons, lambda: {'h': FauxHTTP({'/sujet': SCRIPT_NTFY, '/hook': SCRIPT_HOOK}), 's': FauxSMTP(SCRIPT_SMTP)},
                 len(SCRIPT_NTFY), oubli=True)
        # 2. Erreurs de construction et de connexion, adresse non ASCII sans SMTPUTF8, journal
        # impossible à ouvrir.
        scenario('erreurs', '''ntfy = "http://127.0.0.1:99999/sujet"
webhook = "http://127.0.0.1:{ferme}/hook"
email_to = "été@exemple.fr"
email_smtp = "smtp://localhost:{s}"
email_from = "Banc<banc@exemple.fr>"
min_level = "critical"
''',{'notifications.jsonl': None}, lambda: {'s': FauxSMTP(['normal'])}, 2)
        # 3. Secrets illisibles, Telegram sans jeton lisible, SMTP fermé.
        scenario('secrets', '''ntfy = "http://127.0.0.1:{h}/sujet"
ntfy_token_file = "secrets/absent"
webhook = "http://127.0.0.1:{h}/hook"
webhook_token_file = "secrets"
telegram_chat_id = "-100200300"
telegram_token_file = "/nulle/part/jeton"
email_to = "a@b.fr"
email_smtp = "smtp://127.0.0.1:{ferme}"
email_from = "a@b.fr"
min_level = "critical"
''', {}, lambda: {'h': FauxHTTP({})}, 1)
        # 4. AUTH LOGIN, HTTPS à certificat non reconnu, serveur muet (délai total de 20 s).
        scenario('login-tls', '''ntfy = "https://127.0.0.2:{t}/sujet"
webhook = "http://127.0.0.1:{h}/lent"
email_to = "a@b.fr"
email_smtp = "smtp://127.0.0.1:{s}"
email_user = "compte"
email_from = "x@y.fr"
min_level = "critical"
''', {}, lambda: {'t': FauxHTTP({}, '127.0.0.2', tls=True), 'h': FauxHTTP({'/lent': ['lent']}),
                  's': FauxSMTP(['login'])}, 1, attente=40)
        # 5. STARTTLS exigé (serveur non local) : absent, puis offert avec un certificat non reconnu,
        # puis une réponse injectée après celle à STARTTLS (lettre 0.11.24 : connexion abandonnée),
        # puis « starttls » annoncé en minuscules (lettre 0.11.26 : la Station passe en TLS).
        scenario('starttls', '''email_to = "a@b.fr"
email_smtp = "smtp://127.0.0.2:{s}"
email_from = "x@y.fr"
min_level = "critical"
''', {}, lambda: {'s': FauxSMTP(['sans_auth', 'starttls', 'injecte', 'starttls_min'], '127.0.0.2', tls=True)}, 4)
        # 6. TLS d'emblée (smtps) vers un certificat non reconnu.
        scenario('smtps', '''email_to = "a@b.fr"
email_smtp = "smtps://127.0.0.2:{s}"
email_from = "x@y.fr"
min_level = "critical"
''', {}, lambda: {'s': FauxSMTP(['normal'], '127.0.0.2', tls=True, implicite=True)}, 1)

        # 7. Ligne d'extension faite d'espaces : lettre 0.11.24 la passe (0.11.23 paniquait et la
        # tâche d'envoi s'arrêtait) ; réponse de plus de 100 000 octets ; flux coupé dans une ligne.
        scenario('ehlo-blanc', '''email_to = "a@b.fr"
email_smtp = "smtp://127.0.0.1:{s}"
email_from = "x@y.fr"
min_level = "critical"
''', {}, lambda: {'s': FauxSMTP(['ehlo_blanc', 'ehlo_blanc', 'trop_grand', 'coupe_ligne'])}, 4)
        COMPTE['ecarts'] += JUGE.fin(COMPTE['ecarts'])
        print(f"banc alertes : {COMPTE['comparaisons']} comparaisons, {COMPTE['ecarts']} écarts")
    finally:
        shutil.rmtree(RACINE, ignore_errors=True)
    sys.exit(1 if COMPTE['ecarts'] else 0)


JUGE = charger_gel().juge('alertes', globals())
main()

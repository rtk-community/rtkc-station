#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Banc du téléchargement de la liste des antennes de l'IGS par la Station C (st_antennes.c) :
l'exécutable C contre de faux serveurs HTTP et HTTPS sur 127.0.0.1 (aucun accès extérieur ; le
Makefile lance ce banc dans un espace de noms réseau sans sortie). Fichiers ANTEX fabriqués ici.

Vérifié : éteint par défaut (aucune connexion aux faux serveurs, aucun essai) ; réglages refusés
sans connexion ou mal formés (rien d'écrit) ; allumage puis téléchargement juste, en HTTP et en
HTTPS (AC du banc), liste identique à tools/antennes_igs.py, empreinte SHA-256, taille, édition
tirée de l'en-tête ou de la redirection ; refus sans perte de la liste en service : fichier
tronqué, coupure en cours de corps, fichier trop gros (annoncé ou reçu), pas un ANTEX, 404,
connexion fermée sans réponse, trop de redirections, redirection de HTTPS vers HTTP, certificat
inconnu ; téléchargement unique à la fois ; adresse par défaut ; relecture après redémarrage ;
téléchargement au démarrage quand il est allumé sans liste ; antennes.toml illisible : éteint ;
réglage écrit par l'installateur (deploy/station/install.sh : question, défaut non, adresse
contrôlée, réglage en place gardé) et relu par la Station.

Usage : python3 -I banc/telechargement.py <rtkc-station C> <racine du dépôt> [préfixe…]"""
import hashlib
import http.client
import http.server
import importlib.util
import json
import os
import shutil
import socket
import ssl
import subprocess
import sys
import threading
import time

CBIN, RACINE_DEPOT = sys.argv[1], sys.argv[2]
PREFIXE = sys.argv[3:]
LENT = 10.0 if PREFIXE else 1.0
RACINE = f'/tmp/essai-0/sa-banc-{os.getpid()}'
COMPTE = {'essais': 0, 'echecs': 0}

_spec = importlib.util.spec_from_file_location('antennes_igs', os.path.join(RACINE_DEPOT, 'tools/antennes_igs.py'))
ref = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ref)


def verifie(cond, quoi):
    COMPTE['essais'] += 1
    if not cond:
        COMPTE['echecs'] += 1
        print(f'ÉCHEC : {quoi}')


# ---- Fichiers ANTEX fabriqués -----------------------------------------------------------------
def rec(t, lab):
    return f'{t:60s}{lab}'


def fabrique(edition='# igs20_2447.atx (fichier fabriqué pour le banc)', nb=600):
    L = [rec('     1.4            M', 'ANTEX VERSION / SYST'), rec('A', 'PCV TYPE / REFANT')]
    if edition:
        L.append(rec(edition, 'COMMENT'))
    L.append(rec('', 'END OF HEADER'))
    for k in range(nb):
        nom = f'BANC{k:05d}.R{k % 7}'
        rad = ['NONE', 'LEIT', 'SCIS', 'TZGD'][k % 4]
        serie = '' if k % 5 else f'{k:08d}'
        if k % 50 == 7:
            nom, rad, serie = 'BLOCK IIR-M', '', f'G{k % 32:02d}'
        L += [rec('', 'START OF ANTENNA'), rec(f'{nom:16s}{rad:4s}{serie:20s}', 'TYPE / SERIAL NO'),
              rec('ROBOT               Geo++ GmbH           0    01-JAN-20', 'METH / BY / # / DATE')]
        if k % 31:
            L += [rec('   G01', 'START OF FREQUENCY'),
                  rec(f'{(k % 13) - 6.25:10.2f}{(k % 7) * 0.33:10.2f}{40 + k % 97 * 0.71:10.2f}', 'NORTH / EAST / UP'),
                  '   NOAZI    0.00   -0.10   -0.30', rec('   G01', 'END OF FREQUENCY')]
        L += [rec('   G02', 'START OF FREQUENCY'), rec('      1.00      2.00     99.00', 'NORTH / EAST / UP'),
              rec('   G02', 'END OF FREQUENCY'), rec('', 'END OF ANTENNA')]
    return ('\n'.join(L) + '\n').encode()


BON = fabrique()
SANS_EDITION = fabrique(edition='', nb=40)
GROS = 64 * 1024 * 1024


class Etat:
    connexions = 0
    lent = threading.Event()


class Gestion(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    autre_port = 0  # port du serveur HTTP (redirection depuis HTTPS)

    def log_message(self, *a):
        pass

    def envoyer(self, code, corps, entetes=(), longueur=None):
        self.send_response(code)
        self.send_header('Content-Length', str(len(corps) if longueur is None else longueur))
        for k, v in entetes:
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(corps)
        self.wfile.flush()

    def do_GET(self):
        Etat.connexions += 1
        c = self.path
        if c == '/pub/igs20.atx':
            self.envoyer(200, BON)
        elif c == '/lien':
            self.envoyer(302, b'', [('Location', '/pub/igs20_2448.atx')])
        elif c == '/pub/igs20_2448.atx':
            self.envoyer(200, SANS_EDITION)
        elif c == '/tronque':
            self.envoyer(200, BON[:len(BON) // 2])
        elif c == '/coupe':
            self.send_response(200)
            self.send_header('Content-Length', str(len(BON)))
            self.end_headers()
            self.wfile.write(BON[:len(BON) // 3])
            self.wfile.flush()
            self.connection.shutdown(socket.SHUT_RDWR)
            self.close_connection = True
        elif c == '/gros-annonce':
            self.send_response(200)
            self.send_header('Content-Length', str(GROS + 1))
            self.end_headers()
            self.wfile.write(BON[:1000])
            self.close_connection = True
        elif c == '/gros-recu':
            self.send_response(200)
            self.send_header('Transfer-Encoding', 'chunked')
            self.end_headers()
            morceau = b'x' * (1 << 20)
            try:
                for _ in range(GROS // len(morceau) + 2):
                    self.wfile.write(b'%x\r\n%s\r\n' % (len(morceau), morceau))
                self.wfile.write(b'0\r\n\r\n')
            except OSError:
                pass
            self.close_connection = True
        elif c == '/html':
            self.envoyer(200, b'<html><body>Bienvenue</body></html>\n', [('Content-Type', 'text/html')])
        elif c == '/boucle':
            self.envoyer(302, b'', [('Location', '/boucle')])
        elif c == '/vers-http':
            self.envoyer(302, b'', [('Location', f'http://127.0.0.1:{Gestion.autre_port}/pub/igs20.atx')])
        elif c == '/lent':
            Etat.lent.wait(30)
            self.envoyer(200, BON)
        elif c == '/ferme':
            self.close_connection = True
            self.connection.shutdown(socket.SHUT_RDWR)
        else:
            self.envoyer(404, b'introuvable\n')


def serveur(contexte=None):
    s = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Gestion)
    s.daemon_threads = True
    if contexte:
        s.socket = contexte.wrap_socket(s.socket, server_side=True)
    threading.Thread(target=s.serve_forever, daemon=True).start()
    return s, s.server_address[1]


def certificats(d):
    def run(*a):
        subprocess.run(a, check=True, capture_output=True)
    run('openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', f'{d}/ac.key', '-out', f'{d}/ac.pem',
        '-days', '2', '-subj', '/CN=AC du banc antennes', '-addext', 'basicConstraints=critical,CA:TRUE',
        '-addext', 'keyUsage=critical,keyCertSign,cRLSign')
    run('openssl', 'req', '-newkey', 'rsa:2048', '-nodes', '-keyout', f'{d}/srv.key', '-out', f'{d}/srv.csr', '-subj',
        '/CN=127.0.0.1')
    with open(f'{d}/ext.cnf', 'w') as f:
        f.write('subjectAltName=IP:127.0.0.1\nbasicConstraints=CA:FALSE\nextendedKeyUsage=serverAuth\n')
    run('openssl', 'x509', '-req', '-in', f'{d}/srv.csr', '-CA', f'{d}/ac.pem', '-CAkey', f'{d}/ac.key',
        '-CAcreateserial', '-out', f'{d}/srv.pem', '-days', '2', '-extfile', f'{d}/ext.cnf')
    run('openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', f'{d}/inc.key', '-out', f'{d}/inc.pem',
        '-days', '2', '-subj', '/CN=127.0.0.1', '-addext', 'subjectAltName=IP:127.0.0.1')


def contexte(d, nom):
    c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    c.load_cert_chain(f'{d}/{nom}.pem', f'{d}/{nom}.key')
    return c


# ---- Station ----------------------------------------------------------------------------------
CONFIG = '''[station]
name = "Banc antennes"

[api]
listen = "127.0.0.1:{port}"

[[pipeline]]
id = "base"
enabled = false

[pipeline.station]
station_id = 1234
ecef = [4201000.5, 177000.25, 4779000.75]
antenna = "TRM59800.00     NONE"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:9"

[[pipeline.output]]
kind = "file"
dir = "rtcm"
'''


def port_libre():
    s = socket.socket()
    s.bind(('127.0.0.1', 0))
    p = s.getsockname()[1]
    s.close()
    return p


class Station:
    def __init__(self, dossier, ac):
        self.d, self.ac = dossier, ac
        self.port = port_libre()
        with open(os.path.join(dossier, 'station.toml'), 'w') as f:
            f.write(CONFIG.format(port=self.port))
        self.cookie = None
        self.p = None

    def lancer(self):
        env = dict(os.environ)
        env['SSL_CERT_FILE'] = self.ac  # magasin du système remplacé par l'AC du banc
        env.pop('SSL_CERT_DIR', None)
        env.pop('STATION_ALLOWED_HOSTS', None)
        # Les visiteurs du banc, sur 127.0.0.1, tiennent lieu d'appareils du réseau local.
        env['STATION_LOCAL_NETWORKS'] = '127.0.0.0/8'
        cfg = os.path.join(self.d, 'station.toml')
        self.log = open(os.path.join(self.d, 'station.log'), 'a')
        self.p = subprocess.Popen(PREFIXE + [CBIN, '--config', cfg], env=env, stdout=self.log, stderr=self.log, cwd=self.d)
        fin = time.time() + 60 * LENT
        while time.time() < fin:
            try:
                socket.create_connection(('127.0.0.1', self.port), timeout=0.2).close()
                return
            except OSError:
                time.sleep(0.1)
            if self.p.poll() is not None:
                break
        raise SystemExit(f'station muette : {open(self.log.name).read()[-2000:]}')

    def arreter(self):
        if self.p and self.p.poll() is None:
            self.p.terminate()
            try:
                self.p.wait(30 * LENT)
            except subprocess.TimeoutExpired:
                self.p.kill()
                self.p.wait()
        self.log.close()
        verifie(self.p.returncode in (0, -15, 143), f'sortie de la station : {self.p.returncode}')

    def req(self, methode, chemin, corps=None, connecte=True):
        c = http.client.HTTPConnection('127.0.0.1', self.port, timeout=60 * LENT)
        h = {'Host': f'127.0.0.1:{self.port}'}
        if corps is not None:
            h.update({'Content-Type': 'application/json', 'Origin': f'http://127.0.0.1:{self.port}'})
            corps = json.dumps(corps).encode() if not isinstance(corps, bytes) else corps
        if connecte and self.cookie:
            h['Cookie'] = f'rtkc_session={self.cookie}'
        elif not connecte:
            h['Forwarded'] = 'for=127.0.0.1'
        c.request(methode, chemin, body=corps, headers=h)
        r = c.getresponse()
        b = r.read()
        sc = r.getheader('set-cookie') or ''
        if 'rtkc_session=' in sc:
            self.cookie = sc.split('rtkc_session=')[1].split(';')[0] or None
        c.close()
        try:
            return r.status, json.loads(b)
        except ValueError:
            return r.status, b

    def connexion(self):
        s, _ = self.req('POST', '/api/login/setup', {'password': 'motdepasse-long'})
        if s != 200:
            s, _ = self.req('POST', '/api/login', {'password': 'motdepasse-long'})
        verifie(s == 200 and self.cookie, f'connexion à la station ({s})')

    def vue(self):
        s, v = self.req('GET', '/api/antennes')
        if s != 200 or not isinstance(v, dict):
            raise SystemExit(f'GET /api/antennes : {s} {v!r}')
        return v

    def attendre(self):
        fin = time.time() + 120 * LENT
        while time.time() < fin:
            v = self.vue()
            if not v.get('en_cours'):
                return v
            time.sleep(0.1)
        raise SystemExit('téléchargement sans fin')

    def mettre_a_jour(self, adresse, attendu=202):
        s, v = self.req('POST', '/api/antennes/reglages', {'adresse': adresse})
        verifie(s == 200, f'réglage de l\'adresse {adresse} : {s} {v}')
        s, v = self.req('POST', '/api/antennes/mettre-a-jour', b'')
        verifie(s == attendu, f'mise à jour de {adresse} : {s} {v}')
        return self.attendre()


def liste_python(b):
    """Liste attendue : tools/antennes_igs.py pour les noms avec G01, plus les génériques sans G01."""
    texte = b.decode('ascii', 'replace')
    p = ref.antennes(texte)
    gen = set()
    for ligne in texte.splitlines():
        if ligne[60:].strip() == 'TYPE / SERIAL NO':
            nom, serie = ligne[0:20], ligne[20:40].strip()
            if not serie and not nom.startswith(('BLOCK', 'GLONASS', 'BEIDOU', 'GALILEO', 'QZSS', 'IRNSS')) and nom.rstrip():
                gen.add(nom.rstrip())
    out = {k: None for k in gen}
    out.update(p)
    return out, p


def installateur(etc, reponse=None, oui=False, choix='', adresse=''):
    """Fonctions antennes_adresse_valide et antennes_igs de deploy/station/install.sh, telles
    quelles, avec runuser, say et die remplacés (aucun compte système, aucun root)."""
    with open(os.path.join(RACINE_DEPOT, 'deploy/station/install.sh')) as f:
        src = f.read()
    debut = src.index('ANT_DEFAUT=')
    valide = src[debut:src.index('\n}\n', debut) + 3]
    debut = src.index('antennes_igs() {')
    fonction = src[debut:src.index('\n}\n', debut) + 3]
    tty = os.path.join(RACINE, 'tty')
    if reponse is None:
        tty = '/nonexistent-tty'
    else:
        with open(tty, 'w') as f:
            f.write(reponse)
    script = ('set -euo pipefail\n'
              'runuser() { [ "$1" = -u ] && [ "$2" = rtkc ] && [ "$3" = -- ] || exit 99; shift 3; "$@"; }\n'
              'say() { echo "say: $*"; }\ndie() { echo "die: $*"; exit 78; }\n'
              f'ETC={etc!r}; TTY={tty!r}; YES={1 if oui else 0}; ANT_IGS={choix!r}; ANT_ADRESSE={adresse!r}\n'
              + valide + fonction + 'antennes_igs\n')
    return subprocess.run(['bash', '-c', script], capture_output=True, text=True)


def adresse_installateur(a):
    with open(os.path.join(RACINE_DEPOT, 'deploy/station/install.sh')) as f:
        src = f.read()
    debut = src.index('ANT_DEFAUT=')
    valide = src[debut:src.index('\n}\n', debut) + 3]
    return subprocess.run(['bash', '-c', 'set -eu\n' + valide + 'antennes_adresse_valide "$1"', 'x', a]).returncode == 0


def main():
    if os.path.exists(RACINE):
        shutil.rmtree(RACINE)
    os.makedirs(RACINE)
    certificats(RACINE)
    _, ph = serveur()
    Gestion.autre_port = ph
    _, ps = serveur(contexte(RACINE, 'srv'))
    _, pi = serveur(contexte(RACINE, 'inc'))
    H = f'http://127.0.0.1:{ph}'
    S = f'https://127.0.0.1:{ps}'
    d = os.path.join(RACINE, 'station')
    os.makedirs(d)
    st = Station(d, f'{RACINE}/ac.pem')
    st.lancer()
    try:
        # 1. Éteint par défaut : aucun contact, aucun essai, pas de liste.
        time.sleep(3 * LENT)
        v = st.vue()
        verifie(v['telechargement'] is False and v['fichier'] is None and v['essai_le'] is None and v['erreur'] is None,
                f'vue par défaut : {v}')
        verifie(v['adresse'] == v['adresse_defaut'] == 'https://files.igs.org/pub/station/general/igs20.atx',
                'adresse par défaut')
        verifie(v['source'].startswith('IGS'), 'source citée')
        s, l = st.req('GET', '/api/antennes/liste')
        verifie(s == 404 and l.get('code') == 'antennes_absentes', f'liste absente : {s}')
        verifie(Etat.connexions == 0, 'aucune connexion aux faux serveurs')
        verifie(not os.path.exists(os.path.join(d, 'antennes.toml')), 'antennes.toml non créé')
        # 2. Réglages : connexion exigée sur une demande relayée ; adresses refusées ; rien d'écrit.
        s, _ = st.req('POST', '/api/antennes/reglages', {'telechargement': True}, connecte=False)
        verifie(s == 401, f'réglage sans connexion : {s}')
        s, _ = st.req('POST', '/api/antennes/mettre-a-jour', b'', connecte=False)
        verifie(s == 401, f'mise à jour sans connexion : {s}')
        st.connexion()
        for a in ['ftp://x/y', 'https://', 'https://exemple.fr/a b', 'https://moi:mdp@exemple.fr/a', 'x' * 600,
                  'javascript:alert(1)', 'https://exemple.fr:99999/', 'https://exemple.fr/é', '']:
            s, r = st.req('POST', '/api/antennes/reglages', {'adresse': a})
            verifie(s == 422 and r.get('code') == 'settings_refused', f'adresse {a[:40]!r} : {s} {r}')
        for c in [{'telechargement': 'oui'}, {'inconnu': 1}, [], {'adresse_defaut': 1}]:
            s, r = st.req('POST', '/api/antennes/reglages', c)
            verifie(s == 422, f'réglage {c} : {s}')
        s, r = st.req('POST', '/api/antennes/reglages', b'{', )
        verifie(s == 422, f'corps illisible : {s}')
        verifie(not os.path.exists(os.path.join(d, 'antennes.toml')), 'rien d\'écrit après les refus')
        s, r = st.req('POST', '/api/antennes/mettre-a-jour', b'')
        verifie(s == 409 and r.get('code') == 'antennes_eteint', f'mise à jour éteinte : {s}')
        # 3. Adresse locale, toujours éteint : écrit, aucun contact.
        s, v = st.req('POST', '/api/antennes/reglages', {'adresse': f'{H}/pub/igs20.atx'})
        verifie(s == 200 and v['adresse'] == f'{H}/pub/igs20.atx' and not v['telechargement'], f'adresse : {s} {v}')
        with open(os.path.join(d, 'antennes.toml')) as f:
            t = f.read()
        verifie('telechargement = false\n' in t and f'adresse = "{H}/pub/igs20.atx"\n' in t, f'antennes.toml : {t}')
        time.sleep(1)
        verifie(Etat.connexions == 0, 'éteint : aucune connexion')
        # 4. Allumé sans liste : téléchargement aussitôt.
        s, v = st.req('POST', '/api/antennes/reglages', {'telechargement': True})
        verifie(s == 200 and v['telechargement'], f'allumage : {s}')
        v = st.attendre()
        f = v['fichier']
        verifie(v['erreur'] is None and f, f'téléchargement HTTP : {v}')
        attendu, py = liste_python(BON)
        verifie(f['sha256'] == hashlib.sha256(BON).hexdigest(), 'empreinte SHA-256')
        verifie(f['octets'] == len(BON) and f['edition'] == 'igs20_2447' and f['version_antex'] == '1.4', f'fichier : {f}')
        verifie(f['antennes'] == len(attendu) and f['sans_g01'] == len(attendu) - len(py), 'nombre d\'antennes')
        s, l = st.req('GET', '/api/antennes/liste')
        verifie(s == 200 and l['antennes'] == attendu, 'liste identique à tools/antennes_igs.py')
        verifie(len(py) > 300, f'{len(py)} antennes avec G01')
        sha_bon = f['sha256']
        # 5. Refus : la liste en service reste.
        for chemin, texte in [('/tronque', 'tronqué'), ('/coupe', 'incomplet'), ('/gros-annonce', 'trop gros'),
                              ('/html', 'pas un fichier ANTEX'), ('/absent', 'répond 404'), ('/ferme', 'impossible'),
                              ('/boucle', 'trop de redirections')] + ([('/gros-recu', 'trop gros')] if not PREFIXE else []):
            v = st.mettre_a_jour(f'{H}{chemin}')
            print(f'  refus {chemin} : {v["erreur"]}')
            verifie(v['erreur'] and texte in v['erreur'], f'{chemin} : {v["erreur"]}')
            verifie(v['fichier'] and v['fichier']['sha256'] == sha_bon, f'{chemin} : liste gardée')
        v = st.mettre_a_jour(f'http://127.0.0.1:{port_libre()}/x.atx')
        verifie(v['erreur'] and 'impossible' in v['erreur'], f'port fermé : {v["erreur"]}')
        # 6. Redirection : édition tirée de l'adresse finale.
        v = st.mettre_a_jour(f'{H}/lien')
        verifie(v['erreur'] is None and v['fichier']['edition'] == 'igs20_2448' and
                v['fichier']['adresse'] == f'{H}/pub/igs20_2448.atx', f'redirection : {v}')
        s, l = st.req('GET', '/api/antennes/liste')
        verifie(l['antennes'] == liste_python(SANS_EDITION)[0], 'liste après redirection')
        # 7. HTTPS : AC du banc ; certificat inconnu ; HTTPS vers HTTP.
        v = st.mettre_a_jour(f'{S}/pub/igs20.atx')
        verifie(v['erreur'] is None and v['fichier']['sha256'] == sha_bon, f'HTTPS : {v}')
        v = st.mettre_a_jour(f'https://127.0.0.1:{pi}/pub/igs20.atx')
        print(f'  refus certificat inconnu : {v["erreur"]}')
        verifie(v['erreur'] and 'certificate' in v['erreur'] and v['fichier']['sha256'] == sha_bon,
                f'certificat inconnu : {v["erreur"]}')
        v = st.mettre_a_jour(f'{S}/vers-http')
        verifie(v['erreur'] and 'https vers http' in v['erreur'], f'HTTPS vers HTTP : {v["erreur"]}')
        # 8. Un seul téléchargement à la fois.
        Etat.lent.clear()
        st.req('POST', '/api/antennes/reglages', {'adresse': f'{H}/lent'})
        s1, _ = st.req('POST', '/api/antennes/mettre-a-jour', b'')
        s2, r2 = st.req('POST', '/api/antennes/mettre-a-jour', b'')
        verifie(s1 == 202 and s2 == 409 and r2.get('code') == 'antennes_en_cours', f'double mise à jour : {s1} {s2}')
        Etat.lent.set()
        v = st.attendre()
        verifie(v['erreur'] is None, f'après /lent : {v["erreur"]}')
        # 9. Adresse par défaut, éteint ; la liste reste.
        s, v = st.req('POST', '/api/antennes/reglages', {'adresse_defaut': True, 'telechargement': False})
        verifie(s == 200 and v['adresse'] == v['adresse_defaut'] and not v['telechargement'] and v['fichier'],
                f'adresse par défaut : {v}')
        with open(os.path.join(d, 'journal-etats.jsonl')) as f:
            verifie('Liste des antennes de l\'IGS' in f.read(), 'changements notés au journal des états')
    finally:
        st.arreter()
    # 10. Redémarrage : liste relue, éteint, aucun contact.
    n0 = Etat.connexions
    st.lancer()
    try:
        time.sleep(3 * LENT)
        v = st.vue()
        verifie(v['fichier'] and v['fichier']['sha256'] == sha_bon and not v['telechargement'] and v['essai_le'] is None,
                f'relecture : {v}')
        verifie(Etat.connexions == n0, 'redémarrage éteint : aucune connexion')
    finally:
        st.arreter()
    # 11. Allumé à la main dans antennes.toml, sans liste : téléchargement au démarrage.
    os.remove(os.path.join(d, 'antennes-igs.json'))
    with open(os.path.join(d, 'antennes.toml'), 'w') as f:
        f.write(f'telechargement = true\nadresse = "{S}/pub/igs20.atx"\n')
    st.lancer()
    try:
        fin = time.time() + 60 * LENT
        v = st.vue()
        while time.time() < fin and not v['fichier']:
            time.sleep(0.2)
            v = st.vue()
        verifie(v['fichier'] and v['fichier']['sha256'] == sha_bon, f'téléchargement au démarrage : {v}')
    finally:
        st.arreter()
    # 12. antennes.toml illisible : éteint.
    with open(os.path.join(d, 'antennes.toml'), 'w') as f:
        f.write('telechargement = true\nclé = 1\n')
    os.remove(os.path.join(d, 'antennes-igs.json'))
    n0 = Etat.connexions
    st.lancer()
    try:
        time.sleep(3 * LENT)
        v = st.vue()
        verifie(not v['telechargement'] and v['fichier'] is None and Etat.connexions == n0, f'toml illisible : {v}')
    finally:
        st.arreter()
    with open(st.log.name) as f:
        journal = f.read()
    verifie('antennes.toml' in journal, 'antennes.toml illisible signalé au journal')
    # 13. Installateur (deploy/station/install.sh) : question, défaut non ; fichier relu par la Station.
    defaut = 'https://files.igs.org/pub/station/general/igs20.atx'
    for i, (nom, kw) in enumerate([('Entrée', {'reponse': '\n'}), ('pas de clavier', {}), ('--yes', {'oui': True}),
                                    ('« n »', {'reponse': 'n\n'}), ('« non »', {'reponse': 'non\n'}),
                                    ('--antennes-igs non', {'choix': 'non', 'reponse': 'o\n'})]):
        voulu = 'true' if i < 3 else 'false'
        e = os.path.join(RACINE, f'inst-{i}')
        os.makedirs(e)
        r = installateur(e, **kw)
        with open(os.path.join(e, 'antennes.toml')) as f:
            t = f.read()
        verifie(r.returncode == 0 and f'telechargement = {voulu}\n' in t and f'adresse = "{defaut}"\n' in t,
                f'installateur {nom} : {r.stdout}{r.stderr} {t}')
        verifie(oct(os.stat(os.path.join(e, 'antennes.toml')).st_mode & 0o777) == '0o640', f'installateur {nom} : droits')
    # « o » avec une adresse locale : la Station lit le réglage et télécharge au démarrage.
    for nom in ('antennes.toml', 'antennes-igs.json'):
        if os.path.exists(os.path.join(d, nom)):
            os.remove(os.path.join(d, nom))
    r = installateur(d, reponse='o\n', adresse=f'{S}/pub/igs20.atx')
    verifie(r.returncode == 0 and 'téléchargement allumé' in r.stdout, f'installateur « o » : {r.stdout}{r.stderr}')
    st.lancer()
    try:
        fin = time.time() + 60 * LENT
        v = st.vue()
        while time.time() < fin and not v['fichier']:
            time.sleep(0.2)
            v = st.vue()
        verifie(v['telechargement'] and v['adresse'] == f'{S}/pub/igs20.atx' and v['fichier'] and
                v['fichier']['sha256'] == sha_bon, f'installateur puis démarrage : {v}')
    finally:
        st.arreter()
    # Réglage en place gardé ; --antennes-igs oui sans question.
    with open(os.path.join(d, 'antennes.toml')) as f:
        avant = f.read()
    r = installateur(d, choix='oui')
    with open(os.path.join(d, 'antennes.toml')) as f:
        verifie(r.returncode == 0 and f.read() == avant and 'gardé' in r.stdout, 'réinstallation : réglage gardé')
    e = os.path.join(RACINE, 'inst-oui')
    os.makedirs(e)
    r = installateur(e, choix='oui')
    with open(os.path.join(e, 'antennes.toml')) as f:
        verifie(r.returncode == 0 and 'telechargement = true\n' in f.read(), '--antennes-igs oui')
    # Adresses refusées par l'installateur (rien d'écrit) ; acceptées.
    for a in ['ftp://x/y', 'https://', 'https:// exemple.fr', 'https://exemple.fr/a b', 'x' * 600,
              'https://exemple.fr/' + 'a' * 500, 'javascript:alert(1)', 'https://exemple.fr/é', '',
              'https://exemple.fr/a"b', 'https://exemple.fr/a\\b', 'https://exemple.fr/#x', '/pub/igs20.atx',
              'https://exemple.fr/\nb']:
        verifie(not adresse_installateur(a), f'installateur, adresse {a[:40]!r} refusée')
        e = os.path.join(RACINE, 'inst-refus')
        os.makedirs(e, exist_ok=True)
        if a:
            r = installateur(e, choix='oui', adresse=a)
            verifie(r.returncode == 78 and not os.path.exists(os.path.join(e, 'antennes.toml')),
                    f'installateur, adresse {a[:40]!r} : rien d\'écrit')
    for a in [defaut, 'http://127.0.0.1:8080/igs20.atx', 'HTTPS://Exemple.fr/a?b=c&d=e', 'https://[::1]/x.atx']:
        verifie(adresse_installateur(a), f'installateur, adresse {a!r} acceptée')
    # Adresse admise par l'installateur mais refusée par la Station (port hors bornes) : éteint.
    for nom in ('antennes.toml', 'antennes-igs.json'):
        if os.path.exists(os.path.join(d, nom)):
            os.remove(os.path.join(d, nom))
    r = installateur(d, choix='oui', adresse='https://exemple.fr:99999/igs20.atx')
    n0 = Etat.connexions
    st.lancer()
    try:
        time.sleep(2 * LENT)
        v = st.vue()
        verifie(r.returncode == 0 and not v['telechargement'] and Etat.connexions == n0,
                f'adresse refusée par la Station : éteint ({v})')
    finally:
        st.arreter()
    print(f'banc antennes : {COMPTE["essais"]} vérifications, {COMPTE["echecs"]} échec(s)')
    if COMPTE['echecs'] == 0:
        shutil.rmtree(RACINE, ignore_errors=True)
    return 1 if COMPTE['echecs'] else 0


if __name__ == '__main__':
    sys.exit(main())

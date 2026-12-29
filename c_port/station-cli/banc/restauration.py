#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Réglages gardés dans un fichier, Station C seule, sur 127.0.0.1, avec un faux caster et un faux hub :

  R2.  aucun export ne change secrets/ ni ne laisse un fichier de réglages, dossier temporaire compris ;
  R3.  chaque clé *_file et *_env de st_config.c est classée ;
  R4.  accès : session, origine, méthode, no-store ; mêmes gardes dès le premier démarrage ;
  R9.  un mot de passe laissé vide : la Station démarre, cette sortie est éteinte, l'autre envoie, un nouvel
       export marche ; seule alerte ntfy et SNMP sans valeur : la Station démarre ;
  R10. sans envoyer : aucune connexion au caster ni au hub ; avec : connexions reçues ; sans réponse : 422 ;
  R11. coupure par SIGKILL juste après la réponse, réglages de la page repris au démarrage ;
  R12. Station neuve : aucun mot de passe créé, accès direct sur le réseau local ; mot de passe choisi
       gardé ; station.toml modifié entre-temps : jamais remplacé ;
  R13. deux restaurations de suite, puis retour à chacune des copies, avec tous les mots de passe ;
  R14. ttyS* sans matériel absent de la liste ;
  R15. RTKBase jusqu'au démarrage ; aucun avertissement de st_rtkbase.c sans code ;
  R16. un fichier de 160 Kio passe dans le corps de la demande, pas un octet de plus ;
  R17. journal sans secret, sans contenu, sans nom de fichier ;
  R23. anciennes routes : 404.

Le reste (valeurs, refus, chemins, coupure après chaque écriture) : tests/c_restauration.c, sans réseau.
Données inventées ; aucun récepteur.

  python3 -I banc/restauration.py <rtkc-station C> [préfixe…]      (SCL_VALGRIND : préfixe aussi)
code 0 si tout est conforme"""
import base64
import http.client
import json
import os
import re
import shlex
import shutil
import signal
import socket
import runpy
import subprocess
import sys
import tempfile
import threading
import time

_ports = runpy.run_path(os.path.join(os.path.dirname(__file__), "ports.py"))
port_libre = _ports["port_libre"]

ICI = os.path.dirname(os.path.abspath(__file__))
CBIN = os.path.abspath(sys.argv[1])
PREFIXE = sys.argv[2:] or shlex.split(os.environ.get('SCL_VALGRIND', ''))
if PREFIXE:
    PREFIXE[0] = shutil.which(PREFIXE[0]) or PREFIXE[0]
LENT = 10 if PREFIXE else 1
COMPTE = {'controles': 0, 'echecs': 0}
R = '/api/vigie/restauration'
MAX = 160 << 10


def controle(nom, vrai, detail=''):
    COMPTE['controles'] += 1
    if not vrai:
        COMPTE['echecs'] += 1
        print(f'ÉCHEC {nom} : {detail}', flush=True)


def lire(p):
    try:
        with open(p, 'rb') as f:
            return f.read()
    except OSError:
        return None


def ecrire(p, t, mode=0o600):
    os.makedirs(os.path.dirname(p), 0o700, exist_ok=True)
    with open(p, 'wb') as f:
        f.write(t if isinstance(t, bytes) else t.encode())
    os.chmod(p, mode)


def arbre(d):
    r = {}
    for b, ds, fs in os.walk(d):
        for n in ds + fs:
            p = os.path.join(b, n)
            r[os.path.relpath(p, d)] = os.readlink(p) if os.path.islink(p) else lire(p) if os.path.isfile(p) else None
    return r


class Pair:
    """Serveur muet : garde les demandes reçues, répond `rep`."""

    def __init__(self, rep=None):
        self.recu, self.rep = [], rep
        self.l = socket.create_server(('127.0.0.1', port_libre()))
        self.port = self.l.getsockname()[1]
        threading.Thread(target=self.boucle, daemon=True).start()

    def boucle(self):
        while True:
            try:
                c, _ = self.l.accept()
            except OSError:
                return
            c.settimeout(5)
            d = b''
            try:
                while self.rep and b'\r\n\r\n' not in d:
                    x = c.recv(4096)
                    if not x:
                        break
                    d += x
                if self.rep:
                    c.sendall(self.rep)
                    time.sleep(0.2)
            except OSError:
                pass
            self.recu.append(d)
            c.close()

    def vider(self):
        """Attend que les connexions déjà reçues soient notées : elles le sont une à une, celle-ci en dernier."""
        with socket.create_connection(('127.0.0.1', self.port), 30 * LENT) as c:
            try:
                c.sendall(b'TEMOIN\r\n\r\n')
                while c.recv(4096):
                    pass
            except ConnectionError:
                pass

    def attendre(self, mdp, s=20, depuis=0):
        """Une source est venue avec ce mot de passe (NTRIP 2, « Authorization: Basic » ; NTRIP 1, « SOURCE »)."""
        def venue(d):
            m = re.search(rb'Authorization: Basic (\S+)', d)
            return base64.b64decode(m[1]).endswith(b':' + mdp) if m else d.startswith(b'SOURCE ' + mdp + b' ')
        fin = time.monotonic() + s * LENT
        while time.monotonic() < fin:
            if any(venue(d) for d in self.recu[depuis:]):
                return True
            time.sleep(0.05)
        return False


def trame():
    """Observations factices (type 1077, MSM7 GPS) à l'heure du moment : une sortie attend des données."""
    tow = int((time.time() + 18 - 315964800) * 1000) % 604800000
    b = (1077 << 52 | 12 << 40 | tow << 10).to_bytes(8, 'big') + bytes(60)
    b = b'\xd3' + len(b).to_bytes(2, 'big') + b
    c = 0
    for o in b:
        c ^= o << 16
        for _ in range(8):
            c = (c << 1) ^ (0x1864CFB if c & 0x800000 else 0)
    return b + c.to_bytes(3, 'big')


class Recepteur:
    """Faux récepteur TCP : une trame toutes les 0,3 s à chaque Station connectée."""

    def __init__(self):
        self.l = socket.create_server(('127.0.0.1', port_libre()))
        self.port = self.l.getsockname()[1]
        threading.Thread(target=self.boucle, daemon=True).start()

    def boucle(self):
        while True:
            c, _ = self.l.accept()
            threading.Thread(target=self.envoyer, args=(c,), daemon=True).start()

    @staticmethod
    def envoyer(c):
        try:
            while True:
                c.sendall(trame())
                time.sleep(0.3)
        except OSError:
            c.close()


MDP = 'motdepasse-du-banc'

class Station:
    """L'exécutable dans un dossier jetable, TMPDIR et ports série fictifs à lui."""

    def __init__(self, racine, nom, config=None, secrets=None):
        self.d, self.tmp = os.path.join(racine, nom), os.path.join(racine, nom + '.tmp')
        self.toml, self.pw = f'{self.d}/station.toml', f'{self.d}/secrets/ui-password'
        os.makedirs(self.d)
        os.makedirs(self.tmp)
        self.port = port_libre()
        if config:
            ecrire(self.toml, config + f'[api]\nlisten = "127.0.0.1:{self.port}"\n')
        for k, v in (secrets or {}).items():
            ecrire(f'{self.d}/secrets/{k}', v)
        if 'ui-password' in (secrets or {}):  # accès local libre enregistré avec ce mot de passe
            ecrire(f'{self.d}/acces-local.json', '{"required":false}\n')
        self.p, self.ck = None, None

    def lancer(self, mdp=None, sys_dir=None, dev_dir=None):
        e = {k: v for k, v in os.environ.items() if not k.startswith(('RUST_', 'STATION_', 'RTKC_'))}
        e.update(STATION_LISTEN=f'127.0.0.1:{self.port}', HOME=self.d, TMPDIR=self.tmp, RUST_LOG='info', NOM_CASTER='CANARIvariable')
        # Les visiteurs du banc, sur 127.0.0.1, tiennent lieu d'appareils du réseau local.
        e['STATION_LOCAL_NETWORKS'] = '127.0.0.0/8'
        materiel = self.d + '.ports'
        os.makedirs(materiel + '/sys/class/tty', exist_ok=True)
        for nom in ('by-id', 'by-path'):
            os.makedirs(materiel + '/dev/serial/' + nom, exist_ok=True)
        e.update(STATION_DEV_DIR=materiel + '/dev', STATION_SYS_DIR=materiel + '/sys',
                 STATION_SERIAL_BY_ID=materiel + '/dev/serial/by-id',
                 STATION_SERIAL_BY_PATH=materiel + '/dev/serial/by-path')
        if dev_dir:
            e['STATION_DEV_DIR'] = dev_dir
        if sys_dir:
            e['STATION_SYS_DIR'] = sys_dir
        with open(f'{self.d}.log', 'ab') as f:
            self.p = subprocess.Popen([*PREFIXE, CBIN, '-c', self.toml], cwd=self.d, env=e, stdout=f, stderr=subprocess.STDOUT)
        fin = time.monotonic() + 60 * LENT
        while time.monotonic() < fin and self.p.poll() is None:
            try:
                socket.create_connection(('127.0.0.1', self.port), 1).close()
                break
            except OSError:
                time.sleep(0.05)
        self.ck = None
        if mdp is not None:
            st, j, t = self.req('POST', '/api/login', {'password': mdp})
            self.ck = t.get('set-cookie', '').split(';')[0]
            controle(f'connexion ({os.path.basename(self.d)})', st == 200 and self.ck.startswith('rtkc_session='),
                     (st, j, self.journal()[-600:]))
        else:
            st, j, t = self.req('GET', '/api/login')
            controle(f'accès local sans cookie ({os.path.basename(self.d)})',
                     st == 200 and j['local_access'] and j['logged_in'] and 'set-cookie' not in t, (st, j, self.journal()[-600:]))
        return self

    def journal(self):
        return (lire(f'{self.d}.log') or b'').decode(errors='replace')

    def fin(self, sig=signal.SIGTERM):
        if self.p.poll() is None:
            self.p.send_signal(sig)
        return self.p.wait(60 * LENT)

    def req(self, m, chemin, corps=None, brut=False, session=True, **h):
        """(code, JSON ou octets, en-têtes)."""
        h = {k.replace('_', '-'): v for k, v in h.items()}
        if corps is not None:
            h.setdefault('Content-Type', 'application/json')
            corps = corps if isinstance(corps, bytes) else json.dumps(corps).encode()
        if not session:
            h['Forwarded'] = 'for=127.0.0.1'  # une demande relayée n'est jamais locale
        if session and self.ck:
            h['Cookie'] = self.ck
        c = http.client.HTTPConnection('127.0.0.1', self.port, timeout=60 * LENT)
        try:
            c.request(m, chemin, body=corps, headers=h)
            r = c.getresponse()
            b = r.read()
            t = {k.lower(): v for k, v in r.getheaders()}
            return r.status, b if brut else json.loads(b) if b else None, t
        except ValueError:
            return r.status, None, t
        except (OSError, http.client.HTTPException) as e:
            return 0, {'error': str(e)}, {}
        finally:
            c.close()

    def identifier(self):
        """Un geste protégé demande une session, même en local : refusé d'abord, puis connexion ou premier choix."""
        if self.ck:
            return
        st, j, _ = self.req('POST', R + '/export', {'passwords': True})
        controle('geste protégé sans cookie', st == 401 and j['code'] == 'session_required', (st, j))
        _, j, _ = self.req('GET', '/api/login')
        st, j, t = self.req('POST', '/api/login' if j['configured'] else '/api/login/setup', {'password': MDP})
        self.ck = t.get('set-cookie', '').split(';')[0]
        controle(f'session ouverte ({os.path.basename(self.d)})', st == 200 and self.ck.startswith('rtkc_session='), (st, j))

    def export(self, avec=True):
        self.identifier()
        st, b, t = self.req('POST', R + '/export', {'passwords': avec}, brut=True)
        controle('export', st == 200 and t.get('cache-control') == 'no-store', (st, b))
        return b, t

    def apercu(self, f):
        return self.req('POST', R + '/apercu', {'file_b64': base64.b64encode(f).decode()})[:2]

    def appliquer(self, f, **choix):
        st, a = self.apercu(f)
        if not self.ck and st == 401:  # mot de passe choisi : l'aperçu demande déjà la session
            controle('aperçu sans cookie', a['code'] == 'session_required', a)
            self.identifier()
            st, a = self.apercu(f)
        controle('aperçu', st == 200, (st, a))
        if st != 200:
            return st, a
        self.identifier()
        return self.req('POST', R + '/appliquer', {'file_b64': base64.b64encode(f).decode(), 'apercu': a['apercu'], 'choix': choix})[:2]

    def arretee(self):
        """Attend l'arrêt demandé par la page elle-même."""
        try:
            self.p.wait(30 * LENT)
        except subprocess.TimeoutExpired:
            controle('la Station se relance', False, self.journal()[-400:])
            self.fin()


BASE = '''[station]
name = "Base du Verger"
[[pipeline]]
id = "base"
[pipeline.station]
station_id = 12
llh = [46.500000000, 2.500000000, 210.0000]
antenna_height_m = 1.2500
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:RECEPTEUR"
'''


def sortie(port, m, plus):
    return f'[[pipeline.output]]\nkind = "ntrip"\nhost = "127.0.0.1"\nport = {port}\nmountpoint = "{m}"\n{plus}\n'


def reglages(c1, hub):
    return (BASE + sortie(c1.port, 'UN', 'password_file = "secrets/un"') + sortie(c1.port, 'DEUX', 'password_env = "NOM_CASTER"') +
            f'[[hub]]\nurl = "https://127.0.0.1:{hub.port}"\ntoken_file = "secrets/jeton"\nca_file = "secrets/autorite"\n'
            '[notify]\nntfy = "https://127.0.0.1:9/sujet-essai"\nntfy_token_file = "secrets/ntfy"\n'
            f'[snmp]\nlisten = "127.0.0.1:{port_libre()}"\ncommunity_file = "secrets/snmp"\n')


SECRETS = {'un': 'CANARIun', 'jeton': 'st1.11111111-2222-4333-8444-555555555555.CANARIjeton0123456789012345678901234567', 'ntfy': 'CANARIntfy', 'snmp': 'CANARIsnmp'}


def certificat(racine):
    """Autorité d'essai du faux hub."""
    c = f'{racine}/autorite.pem'
    subprocess.run(['openssl', 'req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256', '-nodes', '-days', '2', '-subj',
                    '/CN=essai', '-keyout', '/dev/null', '-out', c], check=True, capture_output=True)
    return lire(c)


def empreinte(racine):
    """Mot de passe choisi pour vérifier l'accès local sur une Station déjà réglée."""
    s = Station(racine, 'modele').lancer()
    st, j, _ = s.req('POST', '/api/login/setup', {'password': MDP})
    controle('mot de passe du modèle choisi', st == 200 and lire(s.pw), (st, j))
    s.fin()
    return lire(s.pw)


ICY = b'ICY 200 OK\r\n\r\n'



def en_service(racine, caster, hub):
    SECRETS['autorite'] = certificat(racine)
    s = Station(racine, 'depart', reglages(caster, hub), {**SECRETS, 'ui-password': empreinte(racine)}).lancer()
    controle('caster : première source', caster.attendre(b'CANARIun') and caster.attendre(b'CANARIvariable'), caster.recu)
    # R4
    f64 = {'file_b64': ''}
    for ch, corps in ((R + '/export', {'passwords': True}), (R + '/apercu', f64), (R + '/appliquer', f64)):
        st, j, _ = s.req('POST', ch, corps, session=False)
        controle(f'R4 : {ch} sans session', st == 401, (st, j))
        st, j, _ = s.req('POST', ch, corps, Origin='http://piege.exemple.net')
        controle(f'R4 : {ch}, autre origine', st == 403 and j['code'] == 'origin_refused', (st, j))
        controle(f'R4 : GET {ch}', s.req('GET', ch)[0] == 405)
    controle('R4 : date sans session', s.req('GET', R, session=False)[0] == 401)
    s.identifier()
    for mauvais in ({}, {'passwords': 1}, {'passwords': 'oui'}, {'passwords': True, 'x': 1}):
        st, j, _ = s.req('POST', R + '/export', mauvais)
        controle(f'R4 : export {mauvais}', st == 400, (st, j))
    st, j, t = s.req('GET', R)
    controle('jamais téléchargé', (st, j) == (200, {'dernier_ms': None}) and t.get('cache-control') == 'no-store', (st, j, t))
    # R2
    s.identifier()
    avant, avant_secrets = arbre(s.d), arbre(s.d + '/secrets')
    avec, t = s.export()
    nom = t.get('content-disposition', '')
    controle('R2 : nom du fichier', re.fullmatch(r'attachment; filename="rtkc-station-base-du-verger-\d{8}\.json"', nom), nom)
    controle('R2 : secrets/ identique', arbre(s.d + '/secrets') == avant_secrets)
    sans, t = s.export(False)
    nom = t.get('content-disposition', '')
    controle('R2 : nom sans mots de passe', nom.endswith('-sans-mots-de-passe.json"'), nom)
    controle('R2 : secrets/ identique, sans mots de passe', arbre(s.d + '/secrets') == avant_secrets)
    apres = arbre(s.d)
    neufs = [k for k in apres if k not in avant or b'station_toml' in (apres[k] or b'')]
    controle('R2 : aucun fichier de réglages laissé', all(b'pipeline' not in (apres[k] or b'') for k in neufs), neufs)
    controle('R2 : dossier temporaire vide', arbre(s.tmp) == {}, arbre(s.tmp))
    controle('R3 : sans mots de passe', b'CANARI' not in sans and b'CANARIun' in avec and b'CANARIvariable' in avec)
    st, j, _ = s.req('GET', R)
    controle('date à jour', abs((j['dernier_ms'] or 0) / 1000 - time.time()) < 60 * LENT, j)
    # R23
    for m, p in (('GET', '/api/vigie/settings/export'), ('POST', '/api/vigie/settings/import')):
        controle(f'R23 : {p}', s.req(m, p, {} if m == 'POST' else None)[0] == 404)
    # R16 : même fichier, complété par des espaces.
    gros = avec + b' ' * (MAX - len(avec))
    st, a = s.apercu(gros)
    controle('R16 : 160 Kio', st == 200, (st, a))
    st, a = s.apercu(gros + b' ')
    controle('R16 : un octet de plus', st == 413 and a['code'] == 'fichier_trop_gros', (st, a))
    # R10 : sans réponse, rien d'écrit.
    photo = arbre(s.d)
    st, j = s.appliquer(avec)
    controle('R10 : sans réponse', st == 422 and j['code'] == 'envoi_sans_reponse', (st, j))
    apres = arbre(s.d)
    controle('R10 : rien d\'écrit', all(apres.get(k) == v for k, v in photo.items() if k == 'station.toml' or k.startswith('secrets')) and
             set(apres) - set(photo) <= {'.station.toml.write.lock'}, set(apres) - set(photo))
    s.fin()
    caster.vider()
    hub.vider()
    # R17
    journal = s.journal() + ''.join((v or b'').decode(errors='replace') if isinstance(v, bytes) else '' for k, v in arbre(s.d).items()
                                    if not k.startswith('secrets') and not k.startswith('station.toml'))
    controle('R17 : téléchargement noté', 'réglages téléchargés, avec mots de passe' in journal and
             'réglages téléchargés, sans mots de passe' in journal)
    controle('R17 : ni secret ni nom de fichier', 'CANARI' not in journal and 'base-du-verger-' not in journal)
    return avec, sans


def neuves(racine, avec, sans, caster, hub):
    # R12, R10 (sans envoyer)
    s = Station(racine, 'neuve').lancer()
    pw, initiale = lire(s.pw), lire(s.toml)
    controle('R12 : configuration sans chaîne, aucun mot de passe', pw is None and initiale and b'pipeline' not in initiale)
    vide, _ = s.export()
    pw = lire(s.pw)
    controle('R12 : mot de passe choisi pour le premier geste protégé', bool(pw))
    st, j = s.apercu(vide)
    controle('R12 : restauration vide refusée dès le départ', st == 422 and 'aucun récepteur' in str(j), (st, j))
    for ch in ('/apercu', '/appliquer'):
        controle('R4 : Station neuve sans session', s.req('POST', R + ch, {'file_b64': ''}, session=False)[0] == 401)
        controle('R4 : Station neuve, autre origine', s.req('POST', R + ch, {'file_b64': ''}, Origin='http://piege.exemple.net')[0] == 403)
    st, a = s.apercu(avec)
    controle('R12 : aperçu', st == 200 and a['first_setup'] is False and not a['a_completer'] and a['envoi'] == 'choix', (st, a))
    controle('R12 : rien d\'écrit avant le bouton', lire(s.toml) == initiale)
    n_c, n_h = len(caster.recu), len(hub.recu)
    st, j = s.appliquer(avec, envoyer=False)
    controle('R10 : sans envoyer', st == 200 and j['outputs_off'] and j['hub_off'], (st, j))
    s.arretee()
    controle('R12 : ui-password identique', lire(s.pw) == pw)
    s.lancer()
    st, j, _ = s.req('GET', '/api/vigie/mots-de-passe')
    controle('R12 : aucun rappel de mot de passe', st == 200 and j['page']['origine'] is False, j)
    st, j = s.apercu(vide)
    controle('R12 : aperçu sans session refusé', st == 401 and j['code'] == 'session_required', (st, j))
    s.identifier()
    st, j = s.apercu(vide)
    controle('R12 : restauration vide refusée sur une Station réglée', st == 422 and 'aucun récepteur' in str(j), (st, j))
    time.sleep(4 * LENT)
    controle('R10 : aucune connexion', (len(caster.recu), len(hub.recu)) == (n_c, n_h), (caster.recu[n_c:], hub.recu[n_h:]))
    # puis en service, avec envoi ; coupure franche juste après la réponse (R11)
    s.req('POST', '/api/vigie/settings', {'commune': 'Autre'})
    st, j = s.appliquer(avec, envoyer=True)
    controle('R10 : envoyer', st == 200 and not j['outputs_off'] and not j['hub_off'], (st, j))
    s.fin(signal.SIGKILL)
    s.lancer()
    controle('R10 : caster joint', caster.attendre(b'CANARIun', depuis=n_c), caster.recu[n_c:])
    fin = time.monotonic() + 40 * LENT
    while len(hub.recu) == n_h and time.monotonic() < fin:
        time.sleep(0.1)
    controle('R10 : hub joint', len(hub.recu) > n_h)
    st, j, _ = s.req('GET', '/api/vigie/settings')
    controle('R11 : réglages de la page repris', st == 200 and 'Autre' not in json.dumps(j), j)
    controle('R11 : attente effacée', not os.path.exists(s.d + '/restauration-en-cours.json'))
    # R13 : une autre restauration, puis retour à chaque copie.
    st, j = s.appliquer(avec, envoyer=False)
    controle('R13 : troisième restauration', st == 200, (st, j))
    s.arretee()
    copies = sorted(k for k in os.listdir(s.d) if k.startswith('station.toml.avant-'))
    neuves = [c for c in copies if lire(f'{s.d}/{c}') == initiale]
    controle('R13 : état initial puis deux copies avec chaînes', (len(copies), len(neuves)) == (3, 1), copies)
    for c in copies:
        s.lancer()
        avant = lire(s.toml)
        s.identifier()
        st, j, _ = s.req('POST', '/api/settings/apply', {'change': {'op': 'config_restore', 'name': c}})
        if c in neuves:
            controle('R13 : retour à zéro chaîne refusé', st == 422 and 'aucun récepteur' in str(j) and lire(s.toml) == avant, (st, j))
            s.fin()
            continue
        controle('R13 : copie remise', st == 202, (st, j))
        s.arretee()
        t = lire(s.toml).decode()
        refs = re.findall(r'_file = "(secrets/[^"]+)"', t)
        controle('R13 : tous les mots de passe', len(refs) >= 4 and all(lire(f'{s.d}/{r}') for r in refs), refs)
        s.lancer()
        s.fin()
    controle('R17 : restauration notée', 'réglages restaurés, avec mots de passe' in s.journal())
    hors = s.journal() + ''.join(v.decode(errors='replace') for k, v in arbre(s.d).items()
                                 if isinstance(v, bytes) and not k.startswith('secrets') and not k.startswith('station.toml'))
    controle('R17 : aucun secret', 'CANARI' not in hors)

    # Récepteur ajouté après l'aperçu : l'accord ne peut écraser cette nouvelle configuration.
    s = Station(racine, 'perdue', BASE, {'ui-password': lire(f'{racine}/modele/secrets/ui-password')}).lancer(MDP)
    s.fin()
    os.unlink(s.toml)
    pw = lire(s.pw)
    s.lancer(MDP)
    st, a = s.apercu(avec)
    controle('R12 : aperçu avant ajout', st == 200, (st, a))
    ecrire(s.toml, BASE + f'[api]\nlisten = "127.0.0.1:{s.port}"\n')
    ajoutee = lire(s.toml)
    st, j, _ = s.req('POST', R + '/appliquer', {'file_b64': base64.b64encode(avec).decode(), 'apercu': a.get('apercu'), 'choix': {'envoyer': False}})
    controle('R12 : ajout entre aperçu et accord', st == 409 and j['code'] == 'apercu_perime' and lire(s.toml) == ajoutee, (st, j))
    st, j = s.appliquer(avec, envoyer=False)
    controle('R12 : nouveau consentement', st == 200, (st, j))
    s.arretee()
    s.lancer(MDP)
    controle('R12 : autre mot de passe gardé', lire(s.pw) == pw)
    s.fin()

    # R9 : sans mots de passe, un seul rempli.
    s = Station(racine, 'vide').lancer()
    st, a = s.apercu(sans)
    ids = {x.get('mountpoint'): x['id'] for x in a['a_completer'] if x['code'] == 'mdp'}
    controle('R9 : deux mots de passe demandés', set(ids) == {'UN', 'DEUX'}, a['a_completer'])
    n = len(caster.recu)
    st, j = s.appliquer(sans, envoyer=True, secrets={ids['UN']: 'CANARIsaisi'})
    controle('R9 : champs vides acceptés', st == 200, (st, j))
    s.arretee()
    s.lancer()
    controle('R9 : la sortie remplie envoie', caster.attendre(b'CANARIsaisi'), caster.recu[n:])
    time.sleep(2 * LENT)
    controle('R9 : l\'autre est éteinte', not any(b'DEUX' in d for d in caster.recu[n:]), caster.recu[n:])
    b, _ = s.export()
    controle('R9 : nouvel export', b'CANARIsaisi' in b)
    controle('R9 : ni alerte ni SNMP', b'[notify]' not in b and b'[snmp]' not in b)
    s.fin()


RTKBASE = '''[general]
version=2.6.0
[main]
position='{pos}'
com_port='ttyGNSS'
com_port_settings='115200:8:n:1'
receiver='u-blox_ZED-F9P'
receiver_format='ubx'
antenna_info='ADVNULLANTENNA'
tcp_port='5015'
[ntrip_A]
svr_addr_a='127.0.0.1'
svr_port_a='{port}'
svr_pwd_a='CANARIrtkbase'
mnt_name_a='FERME1'
'''


def rtkbase(racine, caster):
    s = Station(racine, 'rtkbase').lancer()
    n = len(caster.recu)
    f = RTKBASE.format(pos='', port=caster.port).encode()
    st, a = s.apercu(f)
    controle('R15 : sans position', st == 200 and a['envoi'] == 'sans' and a['a_completer'][0]['code'] == 'position_absente', (st, a))
    st, j = s.appliquer(f, envoyer=True)
    controle('R15 : envoi refusé', st == 422 and j['code'] == 'position_manquante', (st, j))
    f = RTKBASE.format(pos='46.5 2.5 210.0', port=caster.port).encode()
    st, a = s.apercu(f)
    controle('R15 : aperçu', st == 200 and a['kind'] == 'rtkbase' and a['envoi'] == 'choix' and 'CANARI' not in json.dumps(a), (st, a))
    st, j = s.appliquer(f, envoyer=True)
    controle('R15 : restaurée', st == 200, (st, j))
    s.arretee()
    # Pas de port série ici : le faux récepteur prend sa place, le reste vient du fichier.
    t, n_s = re.subn(r'kind = "serial"\ndevice = "[^"]*"\nbaud = \d+\n', re.search(r'kind = "tcp"\naddress = .*\n', BASE)[0], lire(s.toml).decode())
    controle('R15 : port série du fichier', n_s == 1, t)
    ecrire(s.toml, t)
    s.lancer()
    controle('R15 : caster joint', caster.attendre(b'CANARIrtkbase'), caster.recu[n:])
    s.fin()


def ports(racine):
    """R14 : Linux crée toujours des ttyS ; ceux sans matériel ont le type 0."""
    for typ, attendu in (('0', False), ('4', True)):
        sysd, dev = os.path.join(racine, 'sys' + typ), os.path.join(racine, 'dev' + typ)
        ecrire(f'{sysd}/class/tty/ttyS0/type', typ + '\n', 0o644)
        ecrire(f'{sysd}/class/tty/console/active', 'tty1\n', 0o644)
        os.mkdir(dev)
        maitre, esclave = os.openpty()
        try:
            os.symlink(os.ttyname(esclave), f'{dev}/ttyS0')
            s = Station(racine, 'ports' + typ).lancer(sys_dir=sysd, dev_dir=dev)
            st, j, _ = s.req('GET', '/api/settings')
            l = [p['path'] for p in (j if isinstance(j, list) else j.get('ports', []))]
            controle(f'R14 : ttyS0 de type {typ}', st == 200 and l == ([f'{dev}/ttyS0'] if attendu else []), (st, l))
            s.fin()
        finally:
            os.close(esclave)
            os.close(maitre)


def sources():
    """R3 : clés de secret de st_config.c, toutes classées ; R15 : aucun avertissement sans code."""
    t = lire(os.path.join(ICI, '../../station/src/st_config.c')).decode()
    cles = set(re.findall(r'\{"([a-z_]+_(?:file|env))", f', t))
    classees = {'password_file', 'password_env', 'ca_file', 'token_file', 'ntfy_token_file', 'webhook_token_file', 'telegram_token_file',
                'email_password_file', 'community_file', 'community_env'}
    controle('R3 : clés classées', cles == classees, cles ^ classees)
    r = lire(os.path.join(ICI, '../../station-reseau/src/st_restauration.c')).decode()
    controle('R3 : clés connues de la restauration', all(f'"{k}"' in r for k in classees), [k for k in classees if f'"{k}"' not in r])
    b = lire(os.path.join(ICI, '../../station-miseenroute/src/st_rtkbase.c')).decode()
    controle('R15 : avertissements codés', not re.search(r'strs_\w+\(&warn', b) and len(re.findall(r'avertir\(&warn, "', b)) >= 10,
             re.findall(r'strs_\w+\(&warn.*', b))


def main():
    global BASE
    BASE = BASE.replace('RECEPTEUR', str(Recepteur().port))
    racine = tempfile.mkdtemp(prefix='rtkc-restauration-')
    caster, hub = Pair(ICY), Pair()
    try:
        sources()
        avec, sans = en_service(racine, caster, hub)
        neuves(racine, avec, sans, caster, hub)
        rtkbase(racine, caster)
        ports(racine)
    finally:
        shutil.rmtree(racine, ignore_errors=True)
    print(f"réglages dans un fichier : {COMPTE['controles']} contrôles, {COMPTE['echecs']} échec(s)")
    sys.exit(1 if COMPTE['echecs'] else 0)


main()

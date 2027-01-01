#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Accès à la page d'une Station C sur la seule boucle locale.

  M1. Accueil sans chaîne et sans cookie ; les écritures distantes restent protégées ;
  M2. avec ou sans mot de passe, rien d'écrit à la mise à jour ; lecture protégée conservée ;
  M3. station.toml perdu : empreinte gardée, --reset-password la remplace ; fichiers illisibles refusés ;
  M6 et M7. Limites de connexion, garde Host et Origin, demandes relayées ;
  M8. refus des mots de passe trop courts ; remise à zéro ;
  M10. option locale, déconnexion des autres appareils et absence de rappel.

M4, M5 et les échecs distants de M6 (adresse publique) : tests/c_cli.c, sans réseau. M9 (jeton de la
maintenance) : station-majour/banc/maintfw.py et station-reseau/banc/limites.py.

Les défauts de lecture (EACCES, EIO, ELOOP) tiennent aussi en root : lien cassé, lien vers soi-même,
dossier à la place du fichier. Aucun récepteur, aucun caster.

  python3 -I banc/mots_de_passe.py <rtkc-station C> [préfixe…]      (SCL_VALGRIND : préfixe aussi)
code 0 si tout est conforme"""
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
import time

_ports = runpy.run_path(os.path.join(os.path.dirname(__file__), "ports.py"))
port_libre = _ports["port_libre"]

CBIN = os.path.abspath(sys.argv[1])
PREFIXE = sys.argv[2:] or shlex.split(os.environ.get('SCL_VALGRIND', ''))
if PREFIXE:
    PREFIXE[0] = shutil.which(PREFIXE[0]) or PREFIXE[0]
MDP = 'motdepasse-du-banc'
COMPTE = {'controles': 0, 'echecs': 0}
CONFIG = '''[station]
name = "Essai"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:9"
[[pipeline.output]]
kind = "tcp_server"
listen = "127.0.0.1:0"
'''
RELAIS = ({'X_Forwarded_For': '127.0.0.1'}, {'Forwarded': 'for=127.0.0.1'}, {'X_Real_IP': '127.0.0.1'})


def controle(nom, vrai, detail=''):
    COMPTE['controles'] += 1
    if not vrai:
        COMPTE['echecs'] += 1
        print(f'ÉCHEC {nom} : {detail}', flush=True)


def lire(p):
    """Contenu, ou None sans fichier."""
    try:
        with open(p, 'rb') as f:
            return f.read()
    except OSError:
        return None


def arbre(d):
    r = {}
    for b, ds, fs in os.walk(d):
        for n in ds + fs:
            p = os.path.join(b, n)
            r[os.path.relpath(p, d)] = os.readlink(p) if os.path.islink(p) else lire(p) if os.path.isfile(p) else None
    return r


class Station:
    """L'exécutable dans un dossier jetable avec des ports série fictifs."""

    def __init__(self, racine, nom, config=None, mdp=None, libre=True):
        self.d = os.path.join(racine, nom)
        self.toml, self.pw = f'{self.d}/station.toml', f'{self.d}/secrets/ui-password'
        os.makedirs(self.d)
        if config:
            with open(self.toml, 'w', encoding='utf-8') as f:
                f.write(config)
        if mdp is not None:
            os.mkdir(f'{self.d}/secrets', 0o700)
            with open(self.pw, 'wb') as f:
                f.write(mdp)
            os.chmod(self.pw, 0o600)
            if libre:  # accès local libre enregistré ; sans ce choix, le mot de passe est demandé
                with open(f'{self.d}/acces-local.json', 'w', encoding='utf-8') as f:
                    f.write('{"required":false}\n')
        self.p, self.journal = None, b''

    def lancer(self, *args, attendre=True):
        self.port = port_libre()
        e = {k: v for k, v in os.environ.items() if not k.startswith(('RUST_', 'STATION_', 'RTKC_'))}
        materiel = self.d + '.ports'
        os.makedirs(materiel + '/sys/class/tty', exist_ok=True)
        for nom in ('by-id', 'by-path'):
            os.makedirs(materiel + '/dev/serial/' + nom, exist_ok=True)
        e.update(STATION_DEV_DIR=materiel + '/dev', STATION_SYS_DIR=materiel + '/sys',
                 STATION_SERIAL_BY_ID=materiel + '/dev/serial/by-id',
                 STATION_SERIAL_BY_PATH=materiel + '/dev/serial/by-path')
        e.update(STATION_LISTEN=f'127.0.0.1:{self.port}', HOME=self.d, RUST_LOG='info')
        # Les visiteurs du banc, sur 127.0.0.1, tiennent lieu d'appareils du réseau local.
        e['STATION_LOCAL_NETWORKS'] = '127.0.0.0/8'
        if attendre and os.path.isfile(self.toml):  # en service, l'adresse d'écoute est dans la configuration
            t = lire(self.toml).decode()
            ecoute = f'listen = "127.0.0.1:{self.port}"\n'
            avant, api, apres = t.partition('[api]\n')
            apres = re.sub(r'\A((?:(?!\[).*\n)*?)listen = .*\n', r'\1', apres)
            with open(self.toml, 'w', encoding='utf-8') as f:
                f.write(avant + '[api]\n' + ecoute + apres if api else t + '\n[api]\n' + ecoute)
        self.f = open(f'{self.d}.log', 'ab')
        self.p = subprocess.Popen([*PREFIXE, CBIN, '-c', self.toml, *args], cwd=self.d, env=e, stdout=self.f,
                                  stderr=subprocess.STDOUT)
        fin = time.monotonic() + 60
        while attendre and time.monotonic() < fin and self.p.poll() is None:
            try:
                socket.create_connection(('127.0.0.1', self.port), 1).close()
                return self
            except OSError:
                time.sleep(0.05)
        if attendre:
            controle('la Station répond', False, self.lignes()[-800:])
        return self

    def lignes(self):
        return lire(f'{self.d}.log').decode(errors='replace')

    def fin(self, tuer=True):
        """Code de sortie."""
        if tuer and self.p.poll() is None:
            self.p.send_signal(signal.SIGTERM)
        try:
            return self.p.wait(60)
        except subprocess.TimeoutExpired:
            self.p.kill()
            self.p.wait()
            return 'arrêtée de force'
        finally:
            self.f.close()

    def req(self, m, chemin, corps=None, ck=None, src='127.0.0.1', **h):
        """(code, objet JSON ou None, en-têtes). h : en-têtes, « _ » pour « - »."""
        h = {k.replace('_', '-'): v for k, v in h.items()}
        if corps is not None:
            h.setdefault('Content-Type', 'application/json')
            corps = json.dumps(corps).encode()
        if ck:
            h['Cookie'] = ck
        c = http.client.HTTPConnection('127.0.0.1', self.port, timeout=60, source_address=(src, 0))
        try:
            c.request(m, chemin, body=corps, headers=h)
            r = c.getresponse()
            b = r.read()
            t = {k.lower(): v for k, v in r.getheaders()}
        except (OSError, http.client.HTTPException) as e:
            return 0, {'error': str(e)}, {}
        finally:
            c.close()
        controle(f'{m} {chemin} : aucun Access-Control-Allow-*', not [k for k in t if k.startswith('access-control')], t)
        try:
            return r.status, json.loads(b) if b else None, t
        except ValueError:
            return r.status, None, t

    def entrer(self, mdp, **k):
        """(code HTTP, code d'erreur, cookie)."""
        s, j, t = self.req('POST', '/api/login', {'password': mdp}, **k)
        return s, (j or {}).get('code'), t.get('set-cookie', '').split(';')[0]


def local(s, configure):
    st, j, h = s.req('GET', '/api/login')
    controle('M1 : accès local, sans session créée', st == 200 and j and j.get('configured') is configure and
             j.get('logged_in') is True and j.get('local_access') is True and j.get('local_password') is False and
             j.get('remote_blocked') is False and 'set-cookie' not in h, (st, j))
    for relais in RELAIS:
        st, j, _ = s.req('GET', '/api/login', **relais)
        controle(f'M1 : état relayé, {relais}', st == 200 and j and j.get('logged_in') is False and
                 j.get('local_access') is False and j.get('remote_blocked') is (not configure), (st, j))
        st, j, _ = s.req('GET', '/api/vigie/mots-de-passe', **relais)
        controle(f'M1 : lecture privée relayée, {relais}', st == 401, (st, j))
        st, j, _ = s.req('POST', '/api/vigie/demarrage/masquer', {}, **relais)
        controle(f'M1 : écriture relayée, {relais}', st == 401, (st, j))


def neuve(racine):
    s = Station(racine, 'neuve').lancer()
    local(s, False)
    controle('M1 : aucun mot de passe créé', not os.path.lexists(s.pw))
    st, j, _ = s.req('POST', '/api/login/local', {'required': True})
    controle('M1 : protection impossible sans mot de passe choisi', st == 422, (st, j))
    controle('M1 : aucun code de mise en route', s.req('POST', '/api/setup/login', {})[0] == 404)
    controle('M1 : aucun enregistrement par l’ancien assistant', s.req('POST', '/api/setup/save', {})[0] == 404)
    st, j, _ = s.req('GET', '/api/setup/survey', X_Setup_Code='AAAAA-AAAAA')
    controle('M1 : accès local distinct de la maintenance', st == 403 and j['code'] == 'maintenance_closed', (st, j))
    for chemin in ('/api/status', '/api/vigie', '/api/settings'):
        st, j, _ = s.req('GET', chemin)
        controle(f'M1 : {chemin} sans chaîne', st == 200 and j.get('pipelines') == [], (st, j))
        if chemin == '/api/vigie':
            controle('M1 : liste visible et aucun port', j.get('demarrage') == {'masque': False} and j.get('detectes') == [], j)
    st, j, _ = s.req('POST', '/api/position/parse', {'text': 'rien'})
    controle('M1 : position/parse sans cookie', st == 422, (st, j))
    # Même sans cookie, la garde des écritures passe avant l'accès local.
    for h, code in (({'Origin': 'http://piege.exemple.net'}, 'origin_refused'), ({'Host': 'piege.exemple.net'}, 'host_refused'),
                    ({'Sec_Fetch_Site': 'cross-site'}, 'origin_refused'),
                    ({'Origin': 'http://piege.exemple.net', 'Content_Type': 'application/x-www-form-urlencoded'}, 'origin_refused')):
        st, j, _ = s.req('POST', '/api/vigie/demarrage/masquer', {}, **h)
        controle(f'M7 : garde locale {h}', st == 403 and j['code'] == code, (st, j))
    st, j, _ = s.req('GET', '/api/login', Upgrade='websocket', Connection='Upgrade', Origin='http://piege.exemple.net')
    controle('M7 : WebSocket étranger', st == 403 and j['code'] == 'origin_refused', (st, j))
    st, j, _ = s.req('GET', '/api/vigie')
    controle('M7 : aucun changement après les refus', st == 200 and j['demarrage'] == {'masque': False}, (st, j))
    initiale = lire(s.toml)
    st, j, _ = s.req('POST', '/api/vigie/demarrage/masquer', {})
    controle('M1 : sans Origin ni Sec-Fetch-Site, écriture locale permise', st == 200 and lire(s.toml) == initiale, (st, j))
    st, j, _ = s.req('GET', '/api/vigie')
    controle('M1 : liste masquée', st == 200 and j.get('demarrage') == {'masque': True}, (st, j))
    st, j, t = s.req('POST', '/api/login/setup', {'password': MDP})
    ck = t.get('set-cookie', '').split(';')[0]
    controle('M1 : choix du mot de passe', st == 200 and ck.startswith('rtkc_session='), st)
    controle('M1 : ui-password écrit en 0600, dossier en 0700',
             os.path.isfile(s.pw) and os.stat(s.pw).st_mode & 0o777 == 0o600 and
             os.stat(os.path.dirname(s.pw)).st_mode & 0o777 == 0o700)
    avant = lire(s.pw)
    controle('M1 : empreinte seulement', avant and MDP.encode() not in avant)
    local(s, True)
    st, j, _ = s.req('POST', '/api/login/local', {'required': True}, ck=ck)
    controle('M10 : protection demandée', st == 200, (st, j))
    controle('M1 : mauvais mot de passe', s.entrer('Admin')[:2] == (403, 'login_refused'))
    st, _, autre = s.entrer(MDP)
    controle('M1 : le mot de passe ouvre la session', st == 200 and autre.startswith('rtkc_session='), st)
    st, _, _ = s.req('POST', '/api/logout', {}, ck=autre)
    controle('M1 : déconnexion', st == 200 and s.req('GET', '/api/vigie/mots-de-passe', ck=autre)[0] == 401, st)
    s.fin()
    t = s.lignes()
    controle('M1 : aucun code dans le journal', 'saisissez' not in t and not re.search(r'\b[A-HJ-NP-Z2-9]{5}-[A-HJ-NP-Z2-9]{5}\b', t), t)
    controle('M1 : ni le mot de passe', MDP not in t and 'admin' not in t, t)
    s.lancer()
    controle('M1 : mot de passe gardé après redémarrage', lire(s.pw) == avant)
    st, j, _ = s.req('GET', '/api/login')
    controle('M10 : protection locale persistante', st == 200 and j['local_password'] and not j['logged_in'] and not j['local_access'], j)
    st, j, _ = s.req('GET', '/api/vigie/mots-de-passe', ck=ck)
    controle('M1 : la session sert encore', st == 200, (st, j))
    controle('M10 : aucun rappel', j == {'page': {'origine': False}, 'ssh': None}, j)
    controle('M10 : rien sans session', s.req('GET', '/api/vigie/mots-de-passe')[0] == 401)
    controle('M10 : pas de route SSH', s.req('POST', '/api/vigie/mots-de-passe/ssh', {}, ck=ck)[0] == 404)
    changer = lambda nouveau, actuel: s.req('POST', '/api/settings/apply', {
        'change': {'op': 'ui_password_set', 'password': nouveau, 'current': actuel}}, ck=ck)
    for court in ('admin', 'admin12'):
        st, j, _ = changer(court, MDP)
        controle(f'M8 : « {court} » refusé comme nouveau mot de passe', st == 422 and lire(s.pw) == avant, (st, j))
    _, _, vieux = s.entrer(MDP)
    st, j, t = changer(MDP + '-nouveau', MDP)
    ck = t.get('set-cookie', '').split(';')[0]
    controle('M10 : changement', st == 200 and ck, (st, j))
    st, j, _ = s.req('GET', '/api/vigie/mots-de-passe', ck=ck)
    controle('M10 : le rappel n\'a plus lieu d\'être', j == {'page': {'origine': False}, 'ssh': None}, (st, j))
    controle('M10 : les autres appareils sont déconnectés', s.req('GET', '/api/vigie/mots-de-passe', ck=vieux)[0] == 401)
    controle('M10 : « admin » refusé après le changement', s.entrer('admin')[0] == 403)
    st, j, _ = s.req('GET', '/api/login')
    controle('M10 : plus d\'« origine »', 'origine' not in (j or {}), j)
    st, j, _ = s.req('POST', '/api/login/local', {'required': False}, ck=ck)
    controle('M10 : protection locale retirée', st == 200, (st, j))
    local(s, True)
    st, j, _ = s.req('POST', '/api/vigie/reset', {'confirm': True}, ck=ck)
    controle('M8 : remise à zéro impossible sans chaîne', st == 422 and 'aucun récepteur à garder' in j['error'], (st, j))
    s.fin()
    with open(s.toml, 'w', encoding='utf-8') as config:
        config.write(CONFIG)
    s.lancer()
    # Remise à zéro : réglages d'usine, mot de passe à choisir ; jamais « admin ».
    st, j, _ = s.req('POST', '/api/vigie/settings', {'commune': 'Essai', 'update_check_daily': False}, ck=ck)
    page = [f'{s.d}/vigie.json', f'{s.d}/vigie-ajouts.json']
    controle('M8 : réglages de la page enregistrés', st == 200 and all(map(os.path.isfile, page)), (st, j))
    st, j, _ = s.req('POST', '/api/vigie/reset', {'confirm': True}, ck=ck)
    controle('M8 : remise à zéro', st == 202, (st, j))
    controle('M8 : réglages de la page effacés', not any(map(os.path.exists, page)))
    s.fin(tuer=False)
    controle('M8 : aucun mot de passe après la remise à zéro', not os.path.exists(s.pw) and os.path.isfile(s.toml))
    s.lancer()
    st, code, _ = s.entrer('admin')
    controle('M8 : « admin » n\'ouvre rien après la remise à zéro', (st, code) == (409, 'login_setup_required'), (st, code))
    st, j, _ = s.req('POST', '/api/login/setup', {'password': 'admin'})
    controle('M8 : « admin » refusé au premier choix', st == 422 and not os.path.exists(s.pw), (st, j))
    s.fin()


def identifiants(racine, empreinte):
    sujet = CONFIG.replace('kind = "tcp_server"', 'kind = "ntrip_caster"\nmountpoint = "BASE"\n'
                           'user = "utilisateur-fictif"\npassword_file = "secrets/local"')
    s = Station(racine, 'identifiants', sujet, empreinte)
    with open(f'{s.d}/secrets/local', 'w', encoding='utf-8') as f:
        f.write('secret-fictif\n')
    s.lancer()
    try:
        for route in ('/api/settings', '/api/config'):
            for entetes in ({}, {'Forwarded': 'for=127.0.0.1'}):
                st, j, _ = s.req('GET', route, **entetes)
                texte = json.dumps(j)
                if entetes:  # visiteur relayé : rien sans connexion
                    controle(f'{route} : connexion demandée', st == 401 and 'utilisateur-fictif' not in texte, st)
                    continue
                controle(f'{route} : identifiant masqué', st == 200 and 'user_masked' in texte and
                         'utilisateur-fictif' not in texte and 'secret-fictif' not in texte, st)
        _, _, ck = s.entrer(MDP)
        st, j, _ = s.req('GET', '/api/settings', ck=ck)
        controle('identifiant du caster visible après connexion', st == 200 and
                 j['pipelines'][0]['outputs'][0].get('user') == 'utilisateur-fictif' and 'secret-fictif' not in str(j))
        change = {'change': {'op': 'local_set', 'index': 0, 'pipeline': 'base', 'kind': 'ntrip_caster',
                             'listen': '127.0.0.1:0', 'mountpoint': 'BASE', 'max_clients': 2}}
        avant = lire(s.toml)
        st, j, _ = s.req('POST', '/api/settings/apply', change)
        controle('édition sans cookie : session demandée, rien de changé', st == 401 and j['code'] == 'session_required' and
                 lire(s.toml) == avant, (st, j))
        st, j, _ = s.req('POST', '/api/settings/apply', change, ck=ck)
        controle('édition avec la session : identifiant conservé', st == 202 and b'utilisateur-fictif' in lire(s.toml), st)
    finally:
        s.fin()


def deja_reglee(racine, empreinte):
    s = Station(racine, 'reglee', CONFIG, empreinte)
    for tour in (1, 2):
        s.lancer()
        local(s, True)
        controle(f'M2 : « admin » refusé (démarrage {tour})', s.entrer('admin')[:2] == (403, 'login_refused'))
        controle(f'M2 : son mot de passe marche (démarrage {tour})', s.entrer(MDP)[0] == 200)
        controle('M2 : arrêt', s.fin() != 'arrêtée de force')
        controle(f'M2 : ui-password identique (démarrage {tour})', lire(s.pw) == empreinte)
    # Venue d'une version qui demandait toujours le mot de passe : il reste demandé en local.
    s = Station(racine, 'venue-de-rc2', CONFIG, empreinte, libre=False)
    for tour in (1, 2):
        s.lancer()
        st, j, _ = s.req('GET', '/api/login')
        controle(f'M2 : protection locale gardée (démarrage {tour})', st == 200 and j['local_password'] and
                 not j['local_access'] and not j['logged_in'] and j['configured'], j)
        controle(f'M2 : rien sans mot de passe (démarrage {tour})', s.req('GET', '/api/vigie/mots-de-passe')[0] == 401)
        controle(f'M2 : son mot de passe marche toujours (démarrage {tour})', s.entrer(MDP)[0] == 200)
        s.fin()
        controle(f'M2 : ui-password gardé (démarrage {tour})', lire(s.pw) == empreinte)
    s = Station(racine, 'sans-mdp', CONFIG)
    for tour in (1, 2):
        s.lancer()
        st, code, _ = s.entrer('admin')
        local(s, False)
        controle(f'M2 : sans mot de passe, « admin » refusé (démarrage {tour})', (st, code) == (409, 'login_setup_required'), (st, code))
        st, j, _ = s.req('GET', '/api/login')
        controle('M2 : à choisir, pas d\'« origine »', j and j.get('configured') is False and 'origine' not in j, j)
        s.fin()
        controle(f'M2 : ui-password toujours absent (démarrage {tour})', not os.path.lexists(s.pw))
    protegee = Station(racine, 'protegee', CONFIG + '[api]\nuser = "lecteur"\n', empreinte).lancer()
    st, j, _ = protegee.req('GET', '/api/login')
    controle('M2 : lecture protégée explicite', st == 200 and j['read_protected'] and not j['local_access'] and not j['logged_in'], j)
    controle('M2 : lecture protégée sans cookie', protegee.req('GET', '/api/settings')[0] == 401)
    st, _, ck = protegee.entrer(MDP)
    controle('M2 : lecture protégée après connexion', st == 200 and protegee.req('GET', '/api/settings', ck=ck)[0] == 200)
    protegee.fin()
    # L'ancienne option ne lance plus de serveur et ne touche aucun fichier.
    for nom, mot in [('sans_mdp', None), ('avec_mdp', empreinte)]:
        ajout = Station(racine, 'ajout-' + nom, CONFIG, mot)
        avant = arbre(ajout.d)
        ajout.lancer('--add-receiver', attendre=False)
        controle('ajout : commande retirée', ajout.fin(tuer=False) == 2 and
                 'Ajoutez le récepteur dans Réglages › Station' in ajout.lignes() and arbre(ajout.d) == avant)


def sans_config(racine, empreinte):
    s = Station(racine, 'perdue', None, empreinte).lancer()
    controle('M3 : station.toml perdu, mot de passe gardé', lire(s.pw) == empreinte)
    controle('M3 : station.toml perdu, « admin » refusé', s.entrer('admin')[0] == 403)
    controle('M3 : station.toml perdu, l\'ancien mot de passe marche', s.entrer(MDP)[0] == 200)
    s.fin()
    os.unlink(s.toml)  # recréé au démarrage précédent, même sans récepteur
    e = {'PATH': s.d, 'HOME': s.d}
    r = subprocess.run([*PREFIXE, CBIN, '--reset-password', '-c', s.toml], input=b'', cwd=s.d, env={**os.environ, **e}, capture_output=True, timeout=120)
    m = re.search(r'mot de passe de la station : (\S{20})\n', r.stdout.decode())
    controle('M3 : --reset-password sans station.toml', r.returncode == 0 and m, (r.returncode, r.stdout, r.stderr))
    controle('M8 : --reset-password dit où le changer', 'Système › Machine' in (r.stdout + r.stderr).decode(), r.stdout)
    if m:
        s.lancer()
        controle('M3 : le mot de passe tiré ouvre une session', s.entrer(m[1])[0] == 200)
        controle('M8 : « admin » toujours refusé', s.entrer('admin')[0] == 403)
        s.fin()
    s = Station(racine, 'dossier-absent')
    s.toml, s.pw = f'{s.d}/etc/station.toml', f'{s.d}/etc/secrets/ui-password'
    s.lancer()
    local(s, False)
    controle('M1 : dossier de configuration créé', os.path.isfile(s.toml) and not os.path.lexists(s.pw))
    s.fin()
    vide = Station(racine, 'rien')
    r = subprocess.run([*PREFIXE, CBIN, '--reset-password', '-c', vide.toml], input=b'', cwd=vide.d, capture_output=True, timeout=120)
    controle('M3 : --reset-password sans rien : refus, rien d\'écrit', r.returncode == 1 and arbre(vide.d) == {}, r)


def illisibles(racine, empreinte):
    def refus(nom, s, texte):
        avant = arbre(s.d)
        s.lancer(attendre=False)
        fin = time.monotonic() + 60
        while s.p.poll() is None and time.monotonic() < fin:
            time.sleep(0.05)
        rc = s.fin()
        controle(f'M3 : {nom}, arrêt', rc == 1, rc)
        controle(f'M3 : {nom}, message', texte in s.lignes(), s.lignes())
        controle(f'M3 : {nom}, rien d\'écrit', arbre(s.d) == avant, arbre(s.d).keys())
    s = Station(racine, 'toml-lien-casse')
    os.symlink('absent.toml', s.toml)
    refus('station.toml est un lien cassé', s, 'configuration illisible')
    s = Station(racine, 'toml-boucle')
    os.symlink('station.toml', s.toml)
    refus('station.toml en boucle', s, 'configuration illisible')
    s = Station(racine, 'pw-dossier')
    os.makedirs(s.pw)
    refus('ui-password est un dossier', s, '--reset-password')
    s = Station(racine, 'pw-lien')
    os.mkdir(f'{s.d}/secrets')
    os.symlink('absent', s.pw)
    refus('ui-password est un lien cassé', s, 'ui-password')
    s = Station(racine, 'pw-abime', None, b'pas une empreinte\n')
    refus('ui-password abîmé', s, '--reset-password')
    s = Station(racine, 'secrets-fichier')
    with open(f'{s.d}/secrets', 'w', encoding='utf-8') as f:
        f.write('x')
    refus('secrets n\'est pas un dossier', s, 'ui-password')
    if os.geteuid() != 0:
        s = Station(racine, 'toml-droit', CONFIG)
        os.chmod(s.d, 0o000)
        s.lancer(attendre=False)
        rc = s.fin(tuer=False)
        os.chmod(s.d, 0o700)
        controle('M3 : dossier interdit, arrêt', rc == 1 and not os.path.lexists(s.pw), rc)


def gardes(nom, s, mdp, ecriture):
    """M7 et M6 : s répond, son mot de passe est mdp ; ecriture : une route d'écriture."""
    st, _, ck = s.entrer(mdp)
    controle(f'M7 : {nom}, connexion', st == 200, st)
    ici = f'http://127.0.0.1:{s.port}'
    for m, p in (('GET', '/api/login'), ('GET', '/vigie/mise-en-route.html'), ('POST', '/api/login'), ('POST', ecriture)):
        st, j, _ = s.req(m, p, {'password': mdp} if m == 'POST' else None, ck=ck, Host='piege.exemple.net')
        controle(f'M7 : {nom}, Host étranger, {m} {p}', st == 403 and (j or {}).get('code') == 'host_refused', (st, j))
    for origine in ('http://piege.exemple.net', 'null', f'http://127.0.0.1:{s.port + 1}', 'http://127.0.0.1'):
        for p in ('/api/login', '/api/login/setup', ecriture):
            st, j, _ = s.req('POST', p, {'password': mdp}, ck=ck, Origin=origine)
            controle(f'M7 : {nom}, Origin {origine}, {p}', st == 403 and (j or {}).get('code') == 'origin_refused', (st, j))
    controle(f'M7 : {nom}, son origine est admise', s.entrer(mdp, Origin=ici)[0] == 200)
    for _ in range(20):
        s.req('POST', '/api/login', {'password': 'faux'}, Origin='http://piege.exemple.net')
        s.req('POST', '/api/login', {'password': 'faux'}, Host='piege.exemple.net')
    controle(f'M7 : {nom}, ces refus ne comptent pas', s.entrer(mdp)[0] == 200)
    # Une limite par adresse : la 127.0.0.2 se bloque, la 127.0.0.3 non (moins de 10 échecs en tout).
    codes = [s.entrer('faux', src='127.0.0.2')[0] for _ in range(7)]
    controle(f'M6 : {nom}, échecs puis attente', codes[0] == 403 and codes[-1] == 429, codes)
    controle(f'M6 : {nom}, le bon mot de passe attend aussi', s.entrer(mdp, src='127.0.0.2')[:2] == (429, 'login_locked'))
    controle(f'M7 : {nom}, une autre adresse a sa propre limite', s.entrer(mdp, src='127.0.0.3')[0] == 200)


def main():
    racine = tempfile.mkdtemp(prefix='rtkc-mdp-page-')
    try:
        neuve(racine)
        # Une empreinte vraie, faite par la Station elle-même.
        s = Station(racine, 'modele', CONFIG).lancer()
        controle('modèle : mot de passe choisi', s.req('POST', '/api/login/setup', {'password': MDP})[0] == 200)
        s.fin()
        empreinte = lire(s.pw)
        identifiants(racine, empreinte)
        deja_reglee(racine, empreinte)
        sans_config(racine, empreinte)
        illisibles(racine, empreinte)
        s = Station(racine, 'gardes-neuve', None, empreinte).lancer()
        gardes('Station neuve', s, MDP, '/api/vigie/demarrage/masquer')
        s.fin()
        s = Station(racine, 'gardes-service', CONFIG, empreinte).lancer()
        gardes('en service', s, MDP, '/api/settings/apply')
        s.fin()
    finally:
        shutil.rmtree(racine, ignore_errors=True)
    print(f"mots de passe de la page : {COMPTE['controles']} contrôles, {COMPTE['echecs']} échec(s)")
    sys.exit(1 if COMPTE['echecs'] else 0)


main()

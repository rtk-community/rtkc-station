#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Mot de passe de la page d'une Station neuve (« admin »), Station C seule, sur 127.0.0.1 :

  M1. Station neuve : « admin » ouvre l'assistant, ses routes demandent la session, aucun code dans le
      journal ; après l'assistant, « admin » et la session servent encore ;
  M2. Station déjà réglée, avec ou sans mot de passe : rien n'est écrit au démarrage, « admin » refusé ;
  M3. station.toml perdu : le mot de passe présent est gardé et demandé, --reset-password le remplace ;
      station.toml ou ui-password illisible : arrêt avec un message, rien d'écrit ;
  M6. échecs locaux : attente (429), dans l'assistant aussi, une limite par adresse ;
  M7. page d'un autre site (Host, Origin) : refusée par l'assistant et par la Station en service, sans
      compter d'échec, aucun en-tête Access-Control-Allow-* ;
  M8. « admin » refusé comme nouveau mot de passe ; ni la remise à zéro ni --reset-password ne l'écrivent ;
  M10 (partie serveur). GET /api/vigie/mots-de-passe : « origine » vrai, puis faux après le changement.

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
import subprocess
import sys
import tempfile
import time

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
DEMANDE = {'name': 'Ma base', 'input': {'kind': 'tcp', 'address': '127.0.0.1:9'},
           'position': None, 'caster': {'host': '127.0.0.1', 'port': 9, 'mountpoint': 'MP1', 'password': 'secret'}}


def controle(nom, vrai, detail=''):
    COMPTE['controles'] += 1
    if not vrai:
        COMPTE['echecs'] += 1
        print(f'ÉCHEC {nom} : {detail}', flush=True)


def port_libre():
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        return s.getsockname()[1]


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
    """L'exécutable dans un dossier jetable ; assistant ou service selon ce qui s'y trouve."""

    def __init__(self, racine, nom, config=None, mdp=None):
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
        self.p, self.journal = None, b''

    def lancer(self, *args, attendre=True):
        self.port = port_libre()
        e = {k: v for k, v in os.environ.items() if not k.startswith(('RUST_', 'STATION_', 'RTKC_'))}
        e.update(STATION_LISTEN=f'127.0.0.1:{self.port}', HOME=self.d, RUST_LOG='info')
        if os.path.isfile(self.toml):  # en service, l'adresse d'écoute est dans la configuration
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


def neuve(racine):
    s = Station(racine, 'neuve').lancer()
    controle('M1 : ui-password écrit en 0600, dossier en 0700',
             os.path.isfile(s.pw) and os.stat(s.pw).st_mode & 0o777 == 0o600 and
             os.stat(os.path.dirname(s.pw)).st_mode & 0o777 == 0o700)
    controle('M1 : empreinte seulement', b'admin' not in (lire(s.pw) or b'admin'))
    st, j, _ = s.req('GET', '/api/login')
    controle('M1 : la page sait que le mot de passe est celui d\'origine', st == 200 and j and j.get('origine') is True and
             j.get('configured') is True and j.get('logged_in') is False, (st, j))
    routes = [('GET', '/api/setup/ports'), ('POST', '/api/setup/detect'), ('POST', '/api/setup/survey'),
              ('GET', '/api/setup/survey'), ('DELETE', '/api/setup/survey'), ('POST', '/api/setup/test-caster'),
              ('POST', '/api/setup/receiver/preview'), ('POST', '/api/setup/receiver/apply'),
              ('POST', '/api/setup/receiver/restore'), ('POST', '/api/setup/save'), ('POST', '/api/position/parse')]
    for m, p in routes:
        for corps in ([None] if m != 'POST' else [{}, DEMANDE]):
            st, j, _ = s.req(m, p, corps, X_Setup_Code='AAAAA-AAAAA')
            controle(f'M1 : {m} {p} sans session', st == 401 and (j or {}).get('code') == 'login_required', (st, j))
    controle('M1 : mauvais mot de passe', s.entrer('Admin')[:2] == (403, 'login_refused'))
    st, _, ck = s.entrer('admin')
    controle('M1 : « admin » ouvre la session', st == 200 and ck.startswith('rtkc_session='), st)
    st, j, _ = s.req('GET', '/api/setup/ports', ck=ck)
    controle('M1 : la route du code n\'existe plus', s.req('POST', '/api/setup/login', {}, ck=ck)[0] == 404)
    controle('M1 : avec la session', st == 200 and 'ports' in (j or {}), (st, j))
    st, j, _ = s.req('GET', '/api/login', ck=ck)
    controle('M1 : la page se sait connectée', j and j.get('logged_in') is True, j)
    st, j, _ = s.req('POST', '/api/position/parse', {'text': 'rien'}, ck=ck)
    controle('M1 : position/parse avec la session', st == 422, (st, j))
    # Se déconnecter ferme la session de l'assistant.
    _, _, autre = s.entrer('admin')
    st, _, _ = s.req('POST', '/api/logout', {}, ck=autre)
    controle('M1 : déconnexion', st == 200 and s.req('GET', '/api/setup/ports', ck=autre)[0] == 401, st)
    avant = lire(s.pw)
    st, j, _ = s.req('POST', '/api/setup/save', DEMANDE, ck=ck)
    controle('M1 : enregistrement', st == 200, (st, j))
    controle('M1 : l\'assistant s\'arrête', s.fin(tuer=False) == 0)
    t = s.lignes()
    controle('M1 : aucun code dans le journal', 'saisissez' not in t and not re.search(r'\b[A-HJ-NP-Z2-9]{5}-[A-HJ-NP-Z2-9]{5}\b', t), t)
    controle('M1 : ni le mot de passe', 'admin' not in t, t)
    s.lancer()
    controle('M1 : mot de passe gardé après l\'assistant', lire(s.pw) == avant)
    st, j, _ = s.req('GET', '/api/vigie/mots-de-passe', ck=ck)
    controle('M1 : la session de l\'assistant sert encore', st == 200, (st, j))
    controle('M10 : mot de passe d\'origine annoncé', j == {'page': {'origine': True}, 'ssh': None}, j)
    controle('M1 : « admin » sert encore', s.entrer('admin')[0] == 200)
    controle('M10 : rien sans session', s.req('GET', '/api/vigie/mots-de-passe')[0] == 401)
    controle('M10 : pas de route SSH', s.req('POST', '/api/vigie/mots-de-passe/ssh', {}, ck=ck)[0] == 404)
    changer = lambda nouveau, actuel: s.req('POST', '/api/settings/apply', {
        'change': {'op': 'ui_password_set', 'password': nouveau, 'current': actuel}}, ck=ck)
    for court in ('admin', 'admin12'):
        st, j, _ = changer(court, 'admin')
        controle(f'M8 : « {court} » refusé comme nouveau mot de passe', st == 422 and lire(s.pw) == avant, (st, j))
    _, _, vieux = s.entrer('admin')
    st, j, t = changer(MDP, 'admin')
    ck = t.get('set-cookie', '').split(';')[0]
    controle('M10 : changement', st == 200 and ck, (st, j))
    st, j, _ = s.req('GET', '/api/vigie/mots-de-passe', ck=ck)
    controle('M10 : le rappel n\'a plus lieu d\'être', j == {'page': {'origine': False}, 'ssh': None}, (st, j))
    controle('M10 : les autres appareils sont déconnectés', s.req('GET', '/api/vigie/mots-de-passe', ck=vieux)[0] == 401)
    controle('M10 : « admin » refusé après le changement', s.entrer('admin')[0] == 403)
    st, j, _ = s.req('GET', '/api/login')
    controle('M10 : plus d\'« origine »', 'origine' not in (j or {}), j)
    # Remise à zéro : réglages d'usine, mot de passe à choisir ; jamais « admin ».
    st, j, _ = s.req('POST', '/api/vigie/reset', {'confirm': True}, ck=ck)
    controle('M8 : remise à zéro', st == 202, (st, j))
    s.fin(tuer=False)
    controle('M8 : aucun mot de passe après la remise à zéro', not os.path.exists(s.pw) and os.path.isfile(s.toml))
    s.lancer()
    st, code, _ = s.entrer('admin')
    controle('M8 : « admin » n\'ouvre rien après la remise à zéro', (st, code) == (409, 'login_setup_required'), (st, code))
    st, j, _ = s.req('POST', '/api/login/setup', {'password': 'admin'})
    controle('M8 : « admin » refusé au premier choix', st == 422 and not os.path.exists(s.pw), (st, j))
    s.fin()


def deja_reglee(racine, empreinte):
    s = Station(racine, 'reglee', CONFIG, empreinte)
    for tour in (1, 2):
        s.lancer()
        controle(f'M2 : « admin » refusé (démarrage {tour})', s.entrer('admin')[:2] == (403, 'login_refused'))
        controle(f'M2 : son mot de passe marche (démarrage {tour})', s.entrer(MDP)[0] == 200)
        controle('M2 : arrêt', s.fin() != 'arrêtée de force')
        controle(f'M2 : ui-password identique (démarrage {tour})', lire(s.pw) == empreinte)
    s = Station(racine, 'sans-mdp', CONFIG)
    for tour in (1, 2):
        s.lancer()
        st, code, _ = s.entrer('admin')
        controle(f'M2 : sans mot de passe, « admin » refusé (démarrage {tour})', (st, code) == (409, 'login_setup_required'), (st, code))
        st, j, _ = s.req('GET', '/api/login')
        controle('M2 : à choisir, pas d\'« origine »', j and j.get('configured') is False and 'origine' not in j, j)
        s.fin()
        controle(f'M2 : ui-password toujours absent (démarrage {tour})', not os.path.lexists(s.pw))
    # Ajout d'un récepteur : le mot de passe se choisit d'abord, jamais « admin ».
    s.lancer('--add-receiver')
    controle('ajout d\'un récepteur, sans mot de passe : rien d\'écrit', not os.path.lexists(s.pw))
    st, j, _ = s.req('GET', '/api/setup/ports')
    controle('ajout d\'un récepteur : à choisir d\'abord', st == 401 and (j or {}).get('code') == 'login_setup_required', (st, j))
    st, _, t = s.req('POST', '/api/login/setup', {'password': MDP})
    st2 = s.req('GET', '/api/setup/ports', ck=t.get('set-cookie', '').split(';')[0])[0]
    controle('ajout d\'un récepteur : mot de passe choisi, session ouverte', (st, st2) == (200, 200), (st, st2))
    s.fin()
    s = Station(racine, 'ajout', CONFIG, empreinte).lancer('--add-receiver')
    controle('ajout d\'un récepteur : « admin » refusé', s.entrer('admin')[0] == 403)
    controle('ajout d\'un récepteur : mot de passe en place demandé', s.entrer(MDP)[0] == 200)
    s.fin()
    controle('ajout d\'un récepteur : mot de passe gardé', lire(s.pw) == empreinte)


def sans_config(racine, empreinte):
    s = Station(racine, 'perdue', None, empreinte).lancer()
    controle('M3 : station.toml perdu, mot de passe gardé', lire(s.pw) == empreinte)
    controle('M3 : station.toml perdu, « admin » refusé', s.entrer('admin')[0] == 403)
    controle('M3 : station.toml perdu, l\'ancien mot de passe marche', s.entrer(MDP)[0] == 200)
    s.fin()
    e = {'PATH': s.d, 'HOME': s.d}
    r = subprocess.run([*PREFIXE, CBIN, '--reset-password', '-c', s.toml], input=b'', cwd=s.d, env={**os.environ, **e}, capture_output=True, timeout=120)
    m = re.search(r'mot de passe de la station : (\S{20})\n', r.stdout.decode())
    controle('M3 : --reset-password sans station.toml', r.returncode == 0 and m, (r.returncode, r.stdout, r.stderr))
    controle('M8 : --reset-password dit où le changer', 'Système › Machine' in (r.stdout + r.stderr).decode(), r.stdout)
    if m:
        s.lancer()
        controle('M3 : le mot de passe tiré ouvre l\'assistant', s.entrer(m[1])[0] == 200)
        controle('M8 : « admin » toujours refusé', s.entrer('admin')[0] == 403)
        s.fin()
    s = Station(racine, 'dossier-absent')
    s.toml, s.pw = f'{s.d}/etc/station.toml', f'{s.d}/etc/secrets/ui-password'
    s.lancer()
    controle('M1 : dossier de configuration absent, « admin » ouvre l\'assistant', s.entrer('admin')[0] == 200)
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
        deja_reglee(racine, empreinte)
        sans_config(racine, empreinte)
        illisibles(racine, empreinte)
        s = Station(racine, 'gardes-assistant').lancer()
        origine = lire(s.pw) or empreinte
        gardes('assistant', s, 'admin', '/api/setup/save')
        s.fin()
        s = Station(racine, 'gardes-service', CONFIG, origine).lancer()
        gardes('en service', s, 'admin', '/api/settings/apply')
        s.fin()
    finally:
        shutil.rmtree(racine, ignore_errors=True)
    print(f"mots de passe de la page : {COMPTE['controles']} contrôles, {COMPTE['echecs']} échec(s)")
    sys.exit(1 if COMPTE['echecs'] else 0)


main()

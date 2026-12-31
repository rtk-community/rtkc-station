"""Banc du point 5 de la tranche 2 : mise à jour de la Station par le hub (`update::run`, contrat
17). L'exécutable Rust et l'exécutable C, chacun avec son faux hub sur 127.0.0.1 (même plan, même
binaire signé par une clé Ed25519 tirée pour le banc), reçoivent la même configuration. Sont
comparés : les requêtes reçues par chaque faux hub (rapports, téléchargements, octets compris),
l'état `update` de la liaison dans `/api/status`, le code de sortie (75 après la bascule) et
l'arbre `bin/` (versions, liens, marqueurs, historique). Masqués (forme vérifiée) : dates, UUID,
ports, durées mesurées, et la copie de l'exécutable en cours (`@exe`).

À lancer dans un espace de noms réseau sans sortie (station-miseenroute/banc/sans-reseau).
Usage : python3 -I banc/majour.py <rtkc-station Rust> <rtkc-station-publication C> [préfixe C…]"""
import base64
import hashlib
import runpy
import importlib.util
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time
import http.client

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives import serialization

RUST, CBIN = sys.argv[1], sys.argv[2]
PREFIXE = sys.argv[3:]
RACINE = f'/tmp/essai-0/smj-banc-{os.getpid():07d}'
COMPTE = {'comparaisons': 0, 'ecarts': 0}
VERROU = threading.Lock()


PORTS = [20000 + (os.getpid() * 97) % 10000]
# Un programme lancé pendant que port_libre tient un port le garde ouvert jusqu'à son exec : la station
# à qui ce port est rendu ne pouvait alors pas l'ouvrir (« Address already in use », machine chargée).
LANCEMENT = threading.Lock()


def compter_fils_perdus(compte, verrou):
    """Un scénario arrêté par une erreur compte comme un écart : ses comparaisons n'ont pas eu lieu."""
    def perdu(a):
        if a.thread is not None and not a.thread.daemon:
            with verrou:
                compte['ecarts'] += 1
                print(f'ÉCART scénario arrêté : {a.exc_type.__name__} {a.exc_value}')
        if a.exc_type is not SystemExit:
            sys.__excepthook__(a.exc_type, a.exc_value, a.exc_traceback)
    threading.excepthook = perdu


def port_libre():
    """Port d'écoute d'une station, hors de la plage éphémère du noyau (où les faux hubs prennent le
    leur) et jamais rendu deux fois : les scénarios tournent en parallèle."""
    while True:
        with VERROU:
            PORTS[0] += 1
            p = PORTS[0]
        with LANCEMENT, socket.socket() as s:
            try:
                s.bind(('127.0.0.1', p))
                return p
            except OSError:
                continue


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
    with VERROU:
        COMPTE['comparaisons'] += 1
        if a != b:
            COMPTE['ecarts'] += 1
            print(f'ÉCART {nom}\n  Rust : {str(a)[:3000]}\n  C    : {str(b)[:3000]}')


def rep(code, corps, entetes=b'', brut=False):
    b = corps if brut else json.dumps(corps, ensure_ascii=False, separators=(',', ':')).encode()
    raison = {200: 'OK', 202: 'Accepted', 206: 'Partial Content', 403: 'Forbidden', 404: 'Not Found',
              500: 'Internal Server Error'}.get(code, 'X')
    ct = b'application/octet-stream' if brut else b'application/json'
    return (b'HTTP/1.1 %d %s\r\ncontent-type: %s\r\ncontent-length: %d\r\nconnection: close\r\n'
            % (code, raison.encode(), ct, len(b))) + entetes + b'\r\n' + b


CLE = Ed25519PrivateKey.generate()
PUB = 'ed25519:' + base64.b64encode(CLE.public_key().public_bytes(serialization.Encoding.Raw,
                                                                    serialization.PublicFormat.Raw)).decode()
AUTRE = Ed25519PrivateKey.generate()


def canonique(v):
    return json.dumps(v, sort_keys=True, separators=(',', ':'), ensure_ascii=False).encode()


def arch():
    m = os.uname().machine
    return {'arm': 'armv7'}.get(m, m) + '-gnu'


PROJET = runpy.run_path(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'publication.py'))


def plan(binaire, version='9.9.9', cle=CLE, debut=-3600, fin=3600, ident=7, edition='station', taille=None,
         sha=None):
    m = {'edition': edition, 'arch': arch(), 'version': version, 'size': taille or len(binaire),
         'sha256': sha or hashlib.sha256(binaire).hexdigest(), 'published_at_utc': '2026-11-04T12:00:00Z',
         'hub_instance_id': 'hub-banc'}
    m['project'] = PROJET['publication'](m)
    sig = 'ed25519:' + base64.b64encode(cle.sign(canonique(m))).decode()
    t = lambda d: time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime(time.time() + d))
    rel = dict(m, url=f'/api/v1/station/update/{ident}/binary', manifest=m, signature=sig)
    del rel['published_at_utc'], rel['hub_instance_id'], rel['project']
    return {'update_id': ident, 'release': rel, 'not_before_utc': t(debut), 'not_after_utc': t(fin),
            'confirm_within_s': 300}


META = {'api_version': '1.0', 'hub_instance_id': 'hub-banc', 'station_features': [], 'name': 'Hub du banc'}
NORMAL = {
    '/api/v1/meta': [rep(200, META)],
    '/api/v1/station/status': [rep(200, {'mountpoint': 'BANC0', 'state': 'ok', 'features': []})],
    '/api/v1/station/generations': [rep(200, {'source_generation': 3})],
    '/api/v1/station/position-check': [rep(200, {'verdict': 'ok'})],
    '/api/v1/station/stream-advice': [rep(200, {'advice': []})],
    '/api/v1/station/metadata': [rep(200, {'antenna': None})],
    '/api/v1/station/fleet-context': [rep(200, {})],
    '/api/v1/station/telemetry': [rep(202, {'accepted': True})],
    '/api/v1/reports': [rep(202, {'accepted': True})],
    'POST /api/v1/station/update/7/report': [rep(202, {'accepted': True})],
    'POST /api/v1/station/update/4/report': [rep(202, {'accepted': True})],
    'POST /api/v1/station/update/5/report': [rep(404, {'code': 'not_found', 'error': 'ordre inconnu'})],
    'events': ['attente'],
}


class FauxHub:
    def __init__(self, scripts):
        self.scripts = {k: list(v) for k, v in dict(NORMAL, **scripts).items()}
        self.recu = []
        self.l = socket.socket()
        self.l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.l.bind(('127.0.0.1', 0))
        self.l.listen(32)
        self.port = self.l.getsockname()[1]
        self.fin = threading.Event()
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
            c.settimeout(60)
            data = b''
            while b'\r\n\r\n' not in data:
                x = c.recv(65536)
                if not x:
                    return
                data += x
            tete, _, corps = data.partition(b'\r\n\r\n')
            n = 0
            for l in tete.split(b'\r\n')[1:]:
                k, _, v = l.partition(b':')
                if k.strip().lower() == b'content-length':
                    n = int(v)
            while len(corps) < n:
                x = c.recv(65536)
                if not x:
                    break
                corps += x
            ligne = tete.split(b'\r\n')[0].decode()
            methode, cible = ligne.split(' ')[0], ligne.split(' ')[1]
            chemin = cible.split('?')[0]
            cle = 'events' if chemin == '/api/v1/station/events' else (
                f'{methode} {chemin}' if methode != 'GET' else chemin)
            self.recu.append((cle, tete + b'\r\n\r\n' + corps))
            script = self.scripts.get(cle, [rep(404, {'code': 'not_found', 'error': 'inconnu du faux hub'})])
            r = script.pop(0) if len(script) > 1 else script[0]
            if r == 'attente':
                self.fin.wait(200)
                return
            c.sendall(r)
        except OSError:
            pass
        finally:
            try:
                c.close()
            except OSError:
                pass


BASE = '''[station]
name = "Banc mises à jour"

[api]
listen = "127.0.0.1:{port}"

[[pipeline]]
id = "base"
enabled = false

[[pipeline.input]]
kind = "file"
path = "/dev/null"

[[hub]]
url = "http://127.0.0.1:{h}"
token_file = "secrets/hub"
telemetry = false
events = false
reports = false
update = true
update_min_uptime_s = {uptime}
{cle}
'''

UUID = re.compile(rb'[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}')
DATE = re.compile(rb'\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(\.\d+)?Z')
LONGUEUR = re.compile(rb'content-length: \d+')
STABLE = re.compile(rb'stable \(\d+ s\)')
DUREE = re.compile(rb'"(duration_s|stream_gap_s)":[0-9.e+-]+')


def masquer(b, ports):
    if isinstance(b, str):
        b = b.encode()
    for p in ports:
        # port entier seulement, jamais un morceau d'un nombre plus long (garde des chiffres des deux côtés)
        b = re.sub(rb'(?<![0-9])(?<![0-9]\.)' + p.encode() + rb'(?![0-9])(?!\.[0-9])', b'<port>', b)
    b = UUID.sub(b'<uuid>', b)
    b = DATE.sub(b'<date>', b)
    b = STABLE.sub(rb'stable (<s> s)', b)
    # longueur du corps : suit les durées mesurées, masquées ci-dessous (le corps est comparé)
    b = LONGUEUR.sub(b'content-length: <n>', b)
    return DUREE.sub(rb'"\1":<s>', b)


def requete(port, chemin):
    c = http.client.HTTPConnection('127.0.0.1', port, timeout=30)
    try:
        c.request('GET', chemin, headers={'Host': f'127.0.0.1:{port}'})
        return json.loads(c.getresponse().read())
    finally:
        c.close()


def arbre(racine, exe):
    out = []
    for d, sous, fichiers in os.walk(racine):
        for n in sorted(sous + fichiers):
            p = os.path.join(d, n)
            rel = os.path.relpath(p, racine)
            if os.path.islink(p):
                out.append(f'l {rel} {os.readlink(p)}')
                if n in sous:
                    sous.remove(n)
            elif os.path.isdir(p):
                out.append(f'd {rel} {os.stat(p).st_mode & 0o7777:o}')
            else:
                b = open(p, 'rb').read()
                c = '@exe' if b == exe else ('@json:' + b.decode(errors='replace') if n.endswith('.json') else
                                             hashlib.sha256(b).hexdigest()[:16])
                out.append(f'f {rel} {os.stat(p).st_mode & 0o7777:o} {c}')
    return sorted(masquer('\n'.join(out), []).decode().split('\n'))


class Station:
    def __init__(self, nom, binaire, prefixe, faux, uptime, cle, fichiers):
        self.dir = os.path.join(RACINE, nom)
        self.binaire = binaire
        os.makedirs(os.path.join(self.dir, 'secrets'), mode=0o700)
        self.port = port_libre()
        self.faux = faux
        with open(os.path.join(self.dir, 'station.toml'), 'w') as f:
            f.write(BASE.format(port=self.port, h=faux.port, uptime=uptime, cle=cle))
        exe = open(binaire, 'rb').read()
        self.exe = exe
        moi = hashlib.sha256(exe).hexdigest()
        for chemin, contenu in dict({'secrets/hub': 'st1.banc.secret\n'}, **fichiers).items():
            p = os.path.join(self.dir, chemin)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, 'w') as f:
                f.write(contenu.replace('@moi', moi))
            os.chmod(p, 0o600)
        self.ports = [self.dir, str(faux.port), str(self.port), moi]
        env = dict(os.environ, ESSAI_PUBLICATION=PROJET["PUBLIQUE"])
        env['RUST_LOG'] = 'warn'
        env['STATION_BASE_DIR'] = self.dir
        self.log = open(os.path.join(self.dir, 'station.log'), 'w')
        with LANCEMENT:
            self.proc = subprocess.Popen(prefixe + [binaire, '--config', os.path.join(self.dir, 'station.toml')], env=env,
                                         stdout=self.log, stderr=self.log, cwd=self.dir)
        fin = time.time() + 60
        while time.time() < fin:
            try:
                socket.create_connection(('127.0.0.1', self.port), timeout=0.2).close()
                return
            except OSError:
                time.sleep(0.1)
            if self.proc.poll() is not None:
                break
        raise SystemExit(f'{binaire} ne répond pas (code {self.proc.poll()})')

    def releve(self, duree):
        """Attend la sortie du programme (code 75) ou `duree` secondes, relève l'état et arrête."""
        fin = time.time() + duree
        etat = None
        while time.time() < fin and self.proc.poll() is None:
            try:
                etat = requete(self.port, '/api/status')['hubs'][0]['update']
            except (OSError, ValueError, KeyError, IndexError):
                pass
            time.sleep(0.5)
        code = self.proc.poll()
        if code is None:
            etat = requete(self.port, '/api/status')['hubs'][0]['update']
            self.proc.send_signal(signal.SIGTERM)
            try:
                self.proc.wait(timeout=30)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        self.faux.fin.set()
        recu = [(k, masquer(b, self.ports)) for k, b in self.faux.recu
                if k.startswith('POST /api/v1/station/update') or k.startswith('/api/v1/station/update/')]
        bin_ = os.path.join(self.dir, 'bin')
        return {'code': code, 'etat': json.loads(masquer(json.dumps(etat, ensure_ascii=False), self.ports))
                if code is None else 'sorti', 'recu': recu,
                'bin': [masquer(x, self.ports).decode() for x in arbre(bin_, self.exe)] if os.path.isdir(bin_) else None}


# Le Rust installe toute offre du hub dès que la chaîne est stable. Le programme unique C a, en plus, un
# accord de l'administrateur (page Vigie Système › Mises à jour) et, par défaut, une offre y attend cet
# accord (écart voulu, REGLES.md § 7 : nouveauté du C désactivée par défaut). La parité avec le Rust se
# prouve donc avec le choix « installer toutes les versions » (maj_auto = « toutes »), donné aux deux
# exécutables de la même façon (le Rust ne lit pas ce fichier) ; l'attente par défaut a son propre
# essai (station-reseau/tools/essai_vigie_maj_hub.py, scénario « défauts »).
CHOIX_TOUTES = {'vigie.json': '{"maj_auto":"toutes"}\n'}


def scenario(nom, scripts, duree, uptime=0, cle=None, fichiers=None):
    cle = f'update_signing_key = "{PUB}"' if cle is None else cle
    res = [None, None]

    def un(k, qui, binaire, prefixe):
        s = Station(f'{nom}-{qui}', binaire, prefixe, FauxHub(scripts), uptime, cle, dict(CHOIX_TOUTES, **(fichiers or {})))
        res[k] = s.releve(duree)

    fils = [threading.Thread(target=un, args=(0, 'r', RUST, [])), threading.Thread(target=un, args=(1, 'c', CBIN, PREFIXE))]
    for f in fils:
        f.start()
    for f in fils:
        f.join()
    for champ in ('code', 'etat', 'recu', 'bin'):
        if champ == 'recu':
            # écart voulu de l'agent HTTP (au rejeu figé : jugé contre le relevé du Rust de la référence)
            JUGE.ecart('agent HTTP', lambda r, c, cmp: (agent_http(nom, r, c, cmp), c),
                       f'{nom} : {champ}', res[0][champ], res[1][champ], comparer)
        else:
            comparer(f'{nom} : {champ}', res[0][champ], res[1][champ])
    with VERROU:
        etat = res[0]['etat']
        print(f'  {nom} : code {res[0]["code"]}, état {etat.get("state") if isinstance(etat, dict) else etat}, '
              f'{len(res[0]["recu"])} requêtes de mise à jour, {len(res[0]["bin"] or [])} entrées dans bin/')


BIN = b'\x7fELF' + bytes(range(256)) * 40
UPD = '/api/v1/station/update'
BINAIRE = '/api/v1/station/update/7/binary'



AGENT_RUST, AGENT_C = b'\r\nuser-agent: RtkcStation/0.1.0\r\n', b'\r\nuser-agent: RTKCStation/0.1.0\r\n'


def agent_http(nom, r, c, cmp=None):
    """Écart voulu du programme unique (décision du 17/12/2026 : tout renommer) : l'agent HTTP des
    requêtes au hub est « RTKCStation/0.1.0 » en C, « RtkcStation/0.1.0 » dans le Rust. r, c :
    listes (chemin, octets) reçues par le faux hub. Vérifié (Rust : ancien agent exact, jamais le
    nouveau ; C : nouveau exact, jamais l'ancien ; autant de fois), puis les requêtes du Rust sont
    récrites avec l'agent du C ; tout le reste est comparé octet pour octet."""
    cmp = cmp or comparer
    compte = lambda v, t: sum(x[1].count(t) for x in v if isinstance(x, tuple) and isinstance(x[1], bytes))
    n = compte(r, AGENT_RUST)
    if not n:
        return r
    cmp(f'{nom} : agent HTTP (Rust ancien, C nouveau, autant de fois)', (n, 0, n, 0),
        (n, compte(r, AGENT_C), compte(c, AGENT_C), compte(c, AGENT_RUST)))
    return [(x[0], x[1].replace(AGENT_RUST, AGENT_C)) + tuple(x[2:]) if isinstance(x, tuple) and isinstance(x[1], bytes) else x
            for x in r]


def essai_agent_http():
    """Vrai couple ramené à l'égalité ; contre-épreuves en écart : C avec l'ancien agent, C sans agent,
    C qui change autre chose."""
    def req(a, x=b''):
        return [('/u', b'GET /u HTTP/1.1' + a + b'host: h\r\n\r\n' + x)]
    r = req(AGENT_RUST)

    def essai(c):
        vus = []
        return any(vus) if agent_http('essai', r, c, lambda _n, a, b: vus.append(a != b)) == c else True
    with JUGE.auto_essai('agent_http'):
        comparer('essai agent_http (mises à jour) : vrai couple ; ancien agent, sans agent, autre chose', (False, True, True, True),
                 (essai(req(AGENT_C)), essai(r), essai(req(b'\r\n')), essai(req(AGENT_C, b'!'))))


def essai_port_entier():
    """Le port d'essai n'est remplacé que s'il est un nombre entier à lui seul : jamais un morceau
    d'un nombre plus long (port 44073 tiré dans la CI de #315, au milieu de 18446744073709551615 dans
    la réponse « sortie … inconnue » de la Station C : faux écart)."""
    comparer('masquer : port 44073 dans 18446744073709551615', b'sortie 18446744073709551615 inconnue, 127.0.0.1:<port>', masquer(b'sortie 18446744073709551615 inconnue, 127.0.0.1:44073', ['44073']))


def main():
    compter_fils_perdus(COMPTE, VERROU)
    essai_port_entier()
    essai_agent_http()
    os.makedirs(RACINE)
    moitie = len(BIN) // 2
    s = [
        ('bascule', {UPD: [rep(200, plan(BIN))], BINAIRE: [rep(200, BIN, brut=True)]}, 45, {}),
        ('reprise', {UPD: [rep(200, plan(BIN))], BINAIRE: [
            rep(200, BIN[:moitie], brut=True),
            rep(206, BIN[moitie:], b'content-range: bytes %d-%d/%d\r\n' % (moitie, len(BIN) - 1, len(BIN)), brut=True)]},
         45, {}),
        ('plage-fausse', {UPD: [rep(200, plan(BIN))], BINAIRE: [
            rep(200, BIN[:moitie], brut=True),
            rep(206, BIN[moitie:], b'content-range: bytes 0-%d/%d\r\n' % (len(BIN) - 1, len(BIN)), brut=True),
            rep(206, BIN[moitie:], b'content-range: bytes %d-%d/%d\r\n' % (moitie, len(BIN) - 1, len(BIN)), brut=True)]},
         50, {}),
        ('signature', {UPD: [rep(200, plan(BIN, cle=AUTRE))]}, 40, {}),
        ('deja', {UPD: [rep(200, plan(BIN, version='0.1.0'))]}, 40, {}),
        ('plus-tard', {UPD: [rep(200, plan(BIN, debut=3600, fin=7200))]}, 40, {}),
        ('passe', {UPD: [rep(200, plan(BIN, debut=-7200, fin=-3600))]}, 40, {}),
        ('empreinte', {UPD: [rep(200, plan(BIN, sha='0' * 64))], BINAIRE: [rep(200, BIN, brut=True)]}, 40, {}),
        ('trop-long', {UPD: [rep(200, plan(BIN))], BINAIRE: [rep(200, BIN + b'x', brut=True)]}, 95, {}),
        ('absent', {UPD: [rep(200, plan(BIN))], BINAIRE: [rep(404, {'code': 'not_found', 'error': 'x'})]}, 95, {}),
        ('rien', {UPD: [rep(200, {'plan': None})]}, 40, {}),
        ('hors-tunnel', {UPD: [rep(403, {'code': 'vpn_required', 'error': 'tunnel exigé'})]}, 40, {}),
        ('sans-cle', {UPD: [rep(200, plan(BIN))]}, 40, {'cle': ''}),
        ('attente', {UPD: [rep(200, plan(BIN))]}, 40, {'uptime': 3600}),
        ('rapport-refuse', {UPD: [rep(200, plan(BIN, cle=AUTRE))],
                            f'POST {UPD}/7/report': [rep(500, {'code': 'x', 'error': 'panne', 'retryable': True}),
                                                    rep(500, {'code': 'x', 'error': 'panne', 'retryable': True}),
                                                    rep(202, {})]}, 50, {}),
        ('retour', {UPD: [rep(200, {'plan': None})]}, 20,
         {'fichiers': {'bin/rollback.json': '{"update_id":4,"reason":"trois démarrages ratés"}'}}),
        ('confirmation', {UPD: [rep(200, {'plan': None})]}, 25,
         {'fichiers': {'bin/pending.json': '{"update_id":5,"version":"0.1.0","sha256":"@moi",'
                                           '"applied_at_utc":"2026-11-04T12:00:00Z","stream_gap_s":1.5,'
                                           '"confirm_within_s":300}'}}),
        ('autre-version', {UPD: [rep(200, {'plan': None})]}, 20,
         {'fichiers': {'bin/pending.json': '{"update_id":5,"version":"0.0.9","sha256":"00"}'}}),
        ('manuelle', {UPD: [rep(200, {'plan': None})]}, 20,
         {'fichiers': {'bin/pending.json': '{"update_id":0,"origin":"manual","sha256":"@moi"}'}}),
    ]
    fils = []
    for nom, scripts, duree, opts in s:
        if 'cle' in opts and opts['cle'] == '':
            opts = dict(opts, cle='')
        fils.append(threading.Thread(target=scenario, args=(nom, scripts, duree), kwargs=opts))
    for f in fils:
        f.start()
    for f in fils:
        f.join()
    COMPTE['ecarts'] += JUGE.fin(COMPTE['ecarts'])
    print(f'banc mises à jour (update::run) : {COMPTE["comparaisons"]} comparaisons, {COMPTE["ecarts"]} écarts')
    if COMPTE['ecarts'] == 0:
        shutil.rmtree(RACINE, ignore_errors=True)
    sys.exit(1 if COMPTE['ecarts'] else 0)


JUGE = charger_gel().juge('majour', globals())
main()

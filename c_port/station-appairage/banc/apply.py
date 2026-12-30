"""Banc des routes d'écriture de l'API (lot A, tranche 2, appairage) : `POST /api/settings/apply`,
`/api/advice/apply`, `/api/correction/apply`. L'exécutable Rust et l'exécutable C, chacun dans son
dossier avec son propre faux hub (HTTP sur la boucle locale ou HTTPS signé par une AC du banc),
reçoivent les mêmes requêtes dans le même ordre. Sont comparés : statut, type et corps des
réponses, requêtes reçues par le faux hub (octets, en-têtes compris), code de sortie (76 après
un changement enregistré), puis les fichiers écrits (station.toml, copies gardées, secrets et
leurs droits, journaux reglages.jsonl, advice.jsonl, corrections.jsonl, correction-intents/).
Masqués (forme vérifiée) : dates, identifiants tirés au hasard (uuid, suffixes des secrets, nom des
copies), jeton de session, ports et dossiers ; texte des refus 422 de lecture d'un champ composé
(`change`, `patch`, `delta_enu_m` : écart du README, statut et préfixe comparés).

À lancer dans un espace de noms réseau sans sortie (banc/sans_sortie.py).
Usage : python3 -I banc/apply.py <rtkc-station Rust> <rtkc-station C> [préfixe C…]"""
import http.client
import importlib.util
import json
import os
import re
import shutil
import signal
import socket
import ssl
import stat
import subprocess
import sys
import threading
import time

RUST, CBIN = sys.argv[1], sys.argv[2]
PREFIXE = sys.argv[3:]
RACINE = f'/tmp/essai-0/sa-apply-{os.getpid():07d}'
COMPTE = {'comparaisons': 0, 'ecarts': 0}
PKI = {}
SEULS = [s for s in os.environ.get('SA_SCENARIOS', '').split(',') if s]


def port_libre():
    s = socket.socket()
    s.bind(('127.0.0.1', 0))
    p = s.getsockname()[1]
    s.close()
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
        print(f'ÉCART {nom}\n  Rust : {str(a)[:2500]}\n  C    : {str(b)[:2500]}')


def pki():
    d = RACINE
    run = lambda *a: subprocess.run(list(a), check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    run('openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', f'{d}/ac.key', '-out', f'{d}/ac.pem',
        '-days', '2', '-subj', '/CN=AC du banc')
    run('openssl', 'req', '-newkey', 'rsa:2048', '-nodes', '-keyout', f'{d}/hub.key', '-out', f'{d}/hub.csr', '-subj',
        '/CN=127.0.0.1')
    with open(f'{d}/ext.cnf', 'w') as f:
        f.write('subjectAltName=IP:127.0.0.1\nbasicConstraints=critical,CA:FALSE\n')
    run('openssl', 'x509', '-req', '-in', f'{d}/hub.csr', '-CA', f'{d}/ac.pem', '-CAkey', f'{d}/ac.key',
        '-CAcreateserial', '-out', f'{d}/hub.pem', '-days', '2', '-extfile', f'{d}/ext.cnf')
    PKI.update(ac=f'{d}/ac.pem', cert=f'{d}/hub.pem', key=f'{d}/hub.key')
    for nom in ('ac', 'cert'):
        with open(PKI[nom]) as f:
            JUGE.noter_pem(f'PKI_{nom.upper()}', f.read())


def jrep(code, corps, entetes=b''):
    b = corps if isinstance(corps, bytes) else json.dumps(corps, ensure_ascii=False, separators=(',', ':')).encode()
    return (b'HTTP/1.1 %d X\r\ncontent-type: application/json\r\ncontent-length: %d\r\nconnection: close\r\n'
            % (code, len(b))) + entetes + b'\r\n' + b


class FauxHub:
    """Réponses par chemin (`'GET /api/…'`), la dernière répétée ; une valeur appelable reçoit le
    corps de la requête."""

    def __init__(self, scripts, tls=False):
        self.scripts = {k: list(v) for k, v in scripts.items()}
        self.recu = []
        self.l = socket.socket()
        self.l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.l.bind(('127.0.0.1', 0))
        self.l.listen(32)
        self.port = self.l.getsockname()[1]
        self.ctx = None
        if tls:
            self.ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            self.ctx.load_cert_chain(PKI['cert'], PKI['key'])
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
            c.settimeout(30)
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
            cle = ligne.split(' ')[0] + ' ' + ligne.split(' ')[1].split('?')[0]
            # Les requêtes de la liaison de fond (meta, status…) ne sont pas celles des routes.
            if not any(cle.endswith(x) for x in ('/position-check', '/stream-advice', '/reference-change')) and \
                    not cle.startswith('GET /api/v1/station/operations'):
                c.sendall(jrep(404, {'code': 'not_found', 'error': 'hors du banc'}))
                return
            self.recu.append(tete + b'\r\n\r\n' + corps)
            script = self.scripts.get(cle, [jrep(404, {'code': 'not_found', 'error': 'inconnu du faux hub'})])
            r = script.pop(0) if len(script) > 1 else script[0]
            if callable(r):
                r = r(corps)
            if r == 'ferme':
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
name = "Banc apply"

[api]
listen = "127.0.0.1:{port}"

[[pipeline]]
id = "base"
enabled = false

[pipeline.station]
station_id = 1234
ecef = [4201000.5, 177000.25, 4779000.75]

[[pipeline.input]]
kind = "file"
path = "/dev/null"

[[pipeline.output]]
kind = "ntrip"
host = "127.0.0.1"
port = 9
mountpoint = "BANC0"
password_file = "secrets/caster"
{extra}'''

HUB_HTTP = '''
[[hub]]
url = "http://127.0.0.1:{h}"
token_file = "secrets/hub"
pipeline = "base"
telemetry = false
events = false
reports = false
metadata = false
'''
HUB_TLS = '''
[[hub]]
url = "https://127.0.0.1:{h}"
token_file = "secrets/hub"
ca_file = "{ac}"
pipeline = "base"
telemetry = false
events = false
reports = false
metadata = false
'''


def lancer(binaire, dossier, port, prefixe):
    env = dict(os.environ)
    env['RUST_LOG'] = 'warn'
    # Les visiteurs du banc, sur 127.0.0.1, tiennent lieu d'appareils du réseau local.
    env['STATION_LOCAL_NETWORKS'] = '127.0.0.0/8'
    env['ST_HORLOGE_ETAT'] = 'synchro'  # horloge fiable pour les échanges TLS signés du banc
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


UUID = re.compile(rb'[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}')
DATE = re.compile(rb'\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(\.\d+)?(Z|[+-]\d\d:\d\d)')
COPIE = re.compile(rb'station\.toml\.avant-[a-z]+-[0-9A-Za-z_-]+')
HEX32 = re.compile(rb'[0-9a-f]{32}')
EFFECTIVE = re.compile(rb'"effective_at_utc":"[^"]*"')
CREE = re.compile(rb'"created_ms":[0-9]+')
SESSION = re.compile(rb'"id":"[0-9a-f]{12}"')


class Station:
    def __init__(self, nom, binaire, prefixe, extra, faux, fichiers, *, chaine_active=False):
        self.dir = os.path.join(RACINE, nom)
        os.makedirs(os.path.join(self.dir, 'secrets'), mode=0o700)
        self.port = port_libre()
        self.faux = faux
        hp = faux.port if faux else 9
        with open(os.path.join(self.dir, 'station.toml'), 'w') as f:
            modele = BASE.replace('enabled = false', 'enabled = true', 1) if chaine_active else BASE
            f.write(modele.format(port=self.port, extra=extra.format(h=hp, ac=PKI['ac'])))
        fichiers = dict({'secrets/caster': 'motdepasse\n', 'secrets/hub': 'st1.banc.secret\n'}, **fichiers)
        for chemin, contenu in fichiers.items():
            p = os.path.join(self.dir, chemin)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, 'w') as f:
                f.write(contenu)
            os.chmod(p, 0o600)
        self.ports = [self.dir, str(hp), str(self.port)]
        self.proc = lancer(binaire, self.dir, self.port, prefixe)
        self.cookie = None

    def masquer(self, b):
        if isinstance(b, str):
            b = b.encode()
        b = b.replace(self.dir.encode(), b'<dossier>')
        b = COPIE.sub(b'<copie>', b)
        b = UUID.sub(b'<uuid>', b)
        b = DATE.sub(b'<date>', b)
        b = HEX32.sub(b'<hex>', b)
        b = CREE.sub(b'"created_ms":<ms>', b)
        b = SESSION.sub(b'"id":"<session>"', b)
        for p in self.ports[1:]:
            b = re.sub(rb'(?<![0-9])(?<![0-9]\.)' + p.encode() + rb'(?![0-9])(?!\.[0-9])', b'<port>', b)
        return b

    def http(self, methode, chemin, corps=None, ctype='application/json', session=True):
        c = http.client.HTTPConnection('127.0.0.1', self.port, timeout=60)
        h = {'Host': f'127.0.0.1:{self.port}'}
        if corps is not None:
            if ctype:
                h['Content-Type'] = ctype
            if methode == 'POST':
                h['Origin'] = f'http://127.0.0.1:{self.port}'
        if session and self.cookie:
            h['Cookie'] = self.cookie
        elif not session:
            # L'absence de session est un motif de refus pour les demandes relayées.
            h['Forwarded'] = 'for=127.0.0.1'
        try:
            c.request(methode, chemin, body=corps, headers=h)
            r = c.getresponse()
            b = r.read()
            sc = r.getheader('set-cookie')
            if sc:
                self.cookie = sc.split(';')[0]
            return r.status, r.getheader('content-type'), b
        finally:
            c.close()

    def connexion(self):
        st, _, b = self.http('POST', '/api/login/setup', b'{"password":"motdepasse-du-banc","proof":"motdepasse"}')
        if st != 200:
            raise SystemExit(f'connexion refusée : {st} {b[:200]}')

    def fin(self, attendre):
        """Attend la sortie demandée (76) ou arrête la station ; rend le code de sortie."""
        if attendre:
            try:
                return self.proc.wait(timeout=30)
            except subprocess.TimeoutExpired:
                pass
        self.proc.send_signal(signal.SIGTERM)
        try:
            self.proc.wait(timeout=20)
        except subprocess.TimeoutExpired:
            self.proc.kill()
        return 'arrêtée' if not attendre else f'toujours en marche ({self.proc.returncode})'

    def lire(self, rel):
        try:
            with open(os.path.join(self.dir, rel), 'rb') as f:
                return self.masquer(f.read())
        except OSError as e:
            return str(e.errno)

    def fichiers(self):
        out = {}
        for racine, dirs, noms in os.walk(self.dir):
            dirs.sort()
            for n in sorted(noms):
                p = os.path.join(racine, n)
                rel = os.path.relpath(p, self.dir)
                garde = rel == 'station.toml' or rel.startswith('station.toml.avant-') or rel.startswith('secrets/') \
                    or rel in ('reglages.jsonl', 'advice.jsonl', 'corrections.jsonl') or rel.startswith('correction-intents/')
                if not garde or rel in ('secrets/sessions.json', 'secrets/ui-password'):
                    continue
                with open(p, 'rb') as f:
                    contenu = f.read()
                mode = oct(stat.S_IMODE(os.stat(p).st_mode))
                out.setdefault(self.masquer(rel.encode()).decode(), []).append((mode, self.masquer(contenu)))
        return out


def corps_reponse(st, b, statut, ctype):
    b = st.masquer(b)
    if ctype and 'json' in ctype:
        try:
            return json.loads(b)
        except ValueError:
            return b
    if statut == 422 and b.startswith(b'Failed to deserialize the JSON body into the target type:'):
        return b'Failed to deserialize the JSON body into the target type: <texte de serde>'
    return b


# Nom du produit (décision du propriétaire du 17/12/2026 : tout renommer, anciens noms acceptés en
# transition) : le programme unique C dit « RTKC » là où le Rust (oracle) dit « RTK Community »/« RTK Community »,
# dans ces textes seulement : agent HTTP des requêtes au hub, nom du hub dans les refus d'appairage et
# de liaison, nom par défaut d'un hub trouvé, commentaire d'une correction appliquée. Seul endroit de ce
# banc où l'écart est admis : pour chaque texte, le Rust a exactement l'ancien (jamais le nouveau), le C
# exactement le nouveau (jamais l'ancien), autant de fois ; le Rust est alors récrit avec le texte du C,
# et tout est comparé tel quel.
NOMS = [(b'user-agent: RtkcStation/0.1.0', b'user-agent: RTKCStation/0.1.0'),
        # Orthographes antérieures conservées dans le relevé Rust gelé.
        (b'user-agent: MillipedeStation/0.1.0', b'user-agent: RTKCStation/0.1.0'),
        ('correction du hub appliquée par Millipède Station (', 'correction du hub appliquée par RTKC Station ('),
        ('\nname = "Millipède Hub"\n', '\nname = "RTKC Hub"\n'),
        ('aucun Hub de RTK Community ne répond', 'aucun RTKC Hub ne répond'),
        ('pas comme un Hub de RTK Community.', 'pas comme un RTKC Hub.'),
        ("ce n'est pas un Hub de RTK Community (ou", "ce n'est pas un RTKC Hub (ou"),
        ("reliée à un Hub de RTK Community", "reliée à un RTKC Hub"),
        ('correction du hub appliquée par Station de RTK Community (', 'correction du hub appliquée par RTKC Station ('),
        ('\x00Hub de RTK Community\x00', '\x00RTKC Hub\x00'),  # valeur entière d'un champ (nom d'un hub trouvé)
        ('\nname = "Hub de RTK Community"\n', '\nname = "RTKC Hub"\n')]  # sortie du hub écrite dans station.toml par l'appairage


def _txt(t, v):
    """Le motif t dans la forme de v (octets ou texte) ; None si sans objet."""
    if isinstance(v, (bytes, bytearray)):
        return t if isinstance(t, bytes) else t.encode()
    if isinstance(v, str):
        return t if isinstance(t, str) else t.decode()
    return None


def _entier(v):
    # Une valeur texte entière est encadrée de \x00 pour le motif « valeur entière ».
    return '\x00' + v + '\x00' if isinstance(v, str) else v


def compter_n(v, t):
    if isinstance(v, (bytes, bytearray, str)):
        x = _txt(t, v)
        return (_entier(v) if isinstance(v, str) else bytes(v)).count(x)
    if isinstance(v, (list, tuple)):
        return sum(compter_n(x, t) for x in v)
    if isinstance(v, dict):
        return sum(compter_n(x, t) for x in v.values())
    return 0


def remplacer_n(v, a, b):
    if isinstance(v, str):
        return _entier(v).replace(_txt(a, v), _txt(b, v))[1:-1]
    if isinstance(v, (bytes, bytearray)):
        a, b = _txt(a, v), _txt(b, v)
        tete, sep, corps = bytes(v).partition(b'\r\n\r\n')
        d = (len(b) - len(a)) * corps.count(a)
        if sep and d:
            # Requête HTTP dont le corps change de longueur : longueur annoncée remise à jour.
            tete = re.sub(rb'(?im)^(content-length: )(\d+)(?=\r?$)', lambda m: m.group(1) + str(int(m.group(2)) + d).encode(), tete)
        return tete.replace(a, b) + sep + corps.replace(a, b)
    if isinstance(v, list):
        return [remplacer_n(x, a, b) for x in v]
    if isinstance(v, tuple):
        return tuple(remplacer_n(x, a, b) for x in v)
    if isinstance(v, dict):
        return {k: remplacer_n(x, a, b) for k, x in v.items()}
    return v


def noms(nom, r, c, cmp=None):
    cmp = cmp or comparer
    for vieux, neuf in NOMS:
        n = compter_n(r, vieux)
        if not n:
            continue
        lisible = (neuf.decode() if isinstance(neuf, bytes) else neuf).strip('\x00')
        cmp(f'{nom} [nom « {lisible} » : Rust ancien, C nouveau, autant de fois]', (n, 0, n, 0),
            (n, compter_n(r, neuf), compter_n(c, neuf), compter_n(c, vieux)))
        r = remplacer_n(r, vieux, neuf)
    return r


def comparer_noms(nom, r1, r2, q1, q2, f1, f2):
    """Réponses, requêtes au hub et fichiers d'un scénario, avec l'écart voulu des noms (NOMS). Rust
    contre C : noms() appliqué à chacun des trois ensembles, comme avant ; rend aussi la fonction de
    comparaison (comparer). Banc figé (tools/banc_gel.py) : rien n'est récrit ici ; chaque point passe
    par JUGE.ecart, qui au rejeu applique noms() au relevé du Rust de la référence et au C, point par
    point (contrôles jugés en direct), et au gel laisse le Rust tel quel."""
    if not JUGE.actif:
        return noms(nom, r1, r2), noms(nom, q1, q2), noms(nom, f1, f2), comparer

    def cmp_n(point, a, b):
        JUGE.ecart('noms du produit', lambda r, c, cmp: (noms(point, r, c, cmp), c), point, a, b, comparer)
    return r1, q1, f1, cmp_n


def essai_noms():
    """L'outil de l'écart : vrai couple ramené à l'égalité ; contre-épreuves en écart (C avec l'ancien
    nom, C qui change autre chose, nom entier dans une phrase non listée)."""
    r = ([(502, 'application/json', {'error': 'aucun Hub de RTK Community ne répond à « x »', 'name': 'Hub de RTK Community'})],
         [b'GET / HTTP/1.1\r\nuser-agent: RtkcStation/0.1.0\r\n\r\n'])
    c = ([(502, 'application/json', {'error': 'aucun RTKC Hub ne répond à « x »', 'name': 'RTKC Hub'})],
         [b'GET / HTTP/1.1\r\nuser-agent: RTKCStation/0.1.0\r\n\r\n'])

    def essai(cc, rr=r):
        vus = []
        x = noms('essai', rr, cc, lambda _n, a, b: vus.append(a != b))
        return any(vus) or x != cc
    autre = ([(502, 'application/json', {'error': 'un Hub de RTK Community inconnu', 'name': 'x'})], [])

    def post(nom_, n=None):
        corps = ('{"comment":"correction du hub appliquée par %s (E)"}' % nom_).encode()
        return [b'POST / HTTP/1.1\r\ncontent-length: ' + str(len(corps) if n is None else n).encode() + b'\r\n\r\n' + corps]
    toml = lambda nom_: {'station.toml': [('0o600', ('[[pipeline.output]]\nkind = "ntrip"\nname = "%s"\n' % nom_).encode())]}
    with JUGE.auto_essai('noms'):
        comparer('essai noms (appairage) : corps de requête, longueur remise à jour ; longueur fausse en écart', (False, True),
                 (essai(([], post('RTKC Station')), ([], post('Station de RTK Community'))),
                  essai(([], post('RTKC Station', 999)), ([], post('Station de RTK Community')))))
        comparer('essai noms (appairage) : sortie du hub dans station.toml ; ancien nom côté C, autre nom en écart',
                 (False, True, True),
                 (essai(toml('RTKC Hub'), toml('Hub de RTK Community')), essai(toml('Hub de RTK Community'), toml('Hub de RTK Community')),
                  essai(toml('RTKC Hub 2'), toml('Hub de RTK Community'))))
        comparer('essai noms (appairage) : vrai couple ; ancien nom, autre chose ; phrase non listée',
                 (False, True, True, True),
                 (essai(c), essai(r), essai((c[0], [c[1][0].replace(b'GET /', b'GET /x')])),
                  essai(([(502, 'application/json', {'error': 'un RTKC Hub inconnu', 'name': 'x'})], []), autre)))


def scenario(nom, extra, scripts, requetes, fichiers=None, tls=False, sortie=True, connecte=True):
    if SEULS and nom not in SEULS:
        return
    print(f'— scénario {nom}')
    res = {}
    for qui, binaire, prefixe in (('rust', RUST, []), ('c', CBIN, PREFIXE)):
        faux = FauxHub(scripts, tls) if scripts is not None else None
        st = Station(f'{nom}-{qui}', binaire, prefixe, extra, faux, fichiers or {})
        if connecte:
            st.connexion()
        rep = []
        for methode, chemin, corps, *opt in requetes:
            ctype = opt[0] if opt else 'application/json'
            s, ct, b = st.http(methode, chemin, corps, ctype, session=connecte)
            reponse = corps_reponse(st, b, s, ct)
            if nom == 'reglage-mot-de-passe' and s == 200 and not JUGE.geler and (qui == 'c' or JUGE.rejeu):
                # Après changement du mot de passe, la session de la page doit rester ouverte.
                with JUGE.controles('accès local'):
                    regles = {'has_session': True, 'local_access': True, 'local_password': False, 'remote_blocked': False}
                    for cle, valeur in regles.items():
                        comparer(f'{nom} : {cle}', True, reponse.pop(cle, None) is valeur)
            rep.append((s, ct, reponse))
        code = st.fin(sortie)
        recu = [st.masquer(EFFECTIVE.sub(b'"effective_at_utc":"<date>"', r)) for r in (faux.recu if faux else [])]
        res[qui] = (rep, recu, code, st.fichiers())
        if faux:
            faux.l.close()
    (r1, q1, c1, f1), (r2, q2, c2, f2) = res['rust'], res['c']
    r1, q1, f1, cmp_n = comparer_noms(nom, r1, r2, q1, q2, f1, f2)
    for i, (a, b) in enumerate(zip(r1, r2)):
        cmp_n(f'{nom} : réponse {i} ({requetes[i][1]})', a, b)
    cmp_n(f'{nom} : requêtes reçues par le faux hub', q1, q2)
    comparer(f'{nom} : sortie', c1, c2)
    comparer(f'{nom} : fichiers', sorted(f1), sorted(f2))
    for k in sorted(set(f1) & set(f2)):
        cmp_n(f'{nom} : fichier {k}', f1[k], f2[k])


def chg(v):
    return json.dumps({'change': v}, ensure_ascii=False).encode()


def maintenant(decalage=0):
    t = time.gmtime(time.time() + decalage)
    return time.strftime('%Y-%m-%dT%H:%M:%SZ', t)


def pc(delta=(0.1, 0.0, 0.0), age=0, extra=None):
    v = {'hub_instance_id': 'hub-banc', 'mountpoint': 'BANC0', 'suggested_delta_enu_m': list(delta),
         'time_scale': 'UTC', 'observed_at_utc': maintenant(-age), 'stale_after_s': 600,
         'reference': {'reference_generation': 3, 'source_generation': 4}}
    v.update(extra or {})
    return lambda corps: jrep(200, v)


ACK = {'accepted': True, 'applied': False, 'kind': 'reference_change', 'mountpoint': 'BANC0', 'declaration_id': 17,
       'reference_generation': 3}
ADVICE = {'mountpoint': 'BANC0', 'findings': [
    {'code': 'msm_doublon', 'station_patch': {'op': 'drop_types', 'types': [1077, 1087]}},
    {'code': 'glo', 'station_patch': {'op': 'glonass_biases', 'value': 'aligned'}},
    {'code': 'sans_patch'}]}


# ---- Appairage (contrat 20) : faux hub HTTPS qui répond comme un hub ---------------------------
CROCKFORD = '0123456789ABCDEFGHJKMNPQRSTVWXYZ'
HUB_NONCE = 'AAECAwQFBgcICQoLDA0ODw=='


def code_appairage(fp, pub, sn, hn):
    import hashlib
    h = hashlib.sha256(f'rtkc-pairing-v1\n{fp}\n{pub}\n{sn}\n{hn}'.encode()).digest()
    bits = int.from_bytes(h[:5], 'big')
    c = ''.join(CROCKFORD[(bits >> (i * 5)) & 31] for i in range(7, -1, -1))
    return c[:4] + '-' + c[4:]


def signature_ok(tete, methode, chemin, corps, pub):
    """X-Pairing-Signature vérifiée (clé de la Station) : vrai, faux, ou None (pas de clé)."""
    import base64
    import hashlib
    if not pub:
        return None
    h = {}
    for l in tete.split(b'\r\n')[1:]:
        k, _, v = l.partition(b':')
        h[k.strip().lower().decode()] = v.strip().decode()
    try:
        from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey
        k = Ed25519PublicKey.from_public_bytes(base64.b64decode(pub[len('ed25519:'):]))
        m = f'rtkc-pairing-v1 {methode} {chemin} {h["x-pairing-time"]} {hashlib.sha256(corps).hexdigest()}'
        k.verify(base64.b64decode(h['x-pairing-signature']), m.encode())
        return abs(int(h['x-pairing-time']) - time.time()) <= 120
    except Exception:
        return False


class HubAppairage:
    """Hub d'appairage (HTTPS, certificat de l'AC du banc) ; `conduite` choisit les réponses."""

    def __init__(self, conduite):
        import base64
        import hashlib
        self.c = dict(conduite)
        self.recu = []
        self.pub = None
        self.sn = None
        with open(PKI['ac']) as f:
            self.ca = f.read()
        der = base64.b64decode(''.join(l for l in self.ca.splitlines() if not l.startswith('-----')))
        self.fp = hashlib.sha256(der).hexdigest()
        self.polls = list(self.c.get('polls', ['pending', 'accepted']))
        self.l = socket.socket()
        self.l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.l.bind(('127.0.0.1', 0))
        self.l.listen(32)
        self.port = self.l.getsockname()[1]
        self.ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.ctx.load_cert_chain(PKI['cert'], PKI['key'])
        threading.Thread(target=self.boucle, daemon=True).start()

    def boucle(self):
        while True:
            try:
                c, _ = self.l.accept()
            except OSError:
                return
            threading.Thread(target=self.client, args=(c,), daemon=True).start()

    def lire(self, c):
        data = b''
        while b'\r\n\r\n' not in data:
            x = c.recv(65536)
            if not x:
                return None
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
        return tete, corps

    def client(self, c):
        try:
            try:
                c = self.ctx.wrap_socket(c, server_side=True)
            except (ssl.SSLError, OSError):
                c.close()
                return
            c.settimeout(30)
            lu = self.lire(c)
            if not lu:
                return
            tete, corps = lu
            ligne = tete.split(b'\r\n')[0].decode()
            methode, chemin = ligne.split(' ')[0], ligne.split(' ')[1]
            c.sendall(self.repondre(tete, methode, chemin, corps))
        except OSError:
            pass
        finally:
            try:
                c.close()
            except OSError:
                pass

    def note(self, tete, methode, chemin, corps):
        v = None
        if corps:
            try:
                v = json.loads(corps)
            except ValueError:
                v = corps
        if isinstance(v, dict):
            for k in ('station_pub', 'commit', 'station_nonce'):
                if k in v:
                    v[k] = '<' + k + '>'
        entetes = sorted(l.split(b':')[0].strip().lower().decode() for l in tete.split(b'\r\n')[1:])
        self.recu.append((methode, chemin, entetes, v, signature_ok(tete, methode, chemin, corps, self.pub)
                          if chemin.startswith('/api/v1/pairing/') else None))

    def repondre(self, tete, methode, chemin, corps):
        import hashlib
        c = self.c
        if chemin == '/.well-known/rtkc-hub':
            self.recu.append((methode, chemin))
            return jrep(200, {'service': 'rtkc-hub', 'name': c.get('nom', 'Hub du banc'), 'pairing_port': self.port,
                              'pairing_url': f'https://127.0.0.1:{self.port}'})
        if chemin == '/api/v1/station-ca':
            self.recu.append((methode, chemin))
            return jrep(200, {'ca_pem': self.ca})
        self.note(tete, methode, chemin, corps)
        if chemin == '/api/v1/pairing' and methode == 'POST':
            v = json.loads(corps)
            self.pub = v.get('station_pub')
            self.commit = v.get('commit')
            if 'ouverture' in c:
                return c['ouverture']
            return jrep(201, {'id': 'pr1.banc', 'ca_pem': self.ca, 'hub_nonce': HUB_NONCE,
                              'expires_at': maintenant(7 * 86400), 'reveal_before': maintenant(120), 'poll_s': 3,
                              'ca_fingerprint_sha256': c.get('empreinte', ':'.join(self.fp[i:i + 2].upper()
                                                                                    for i in range(0, 64, 2)))})
        if chemin == '/api/v1/pairing/pr1.banc/reveal':
            sn = json.loads(corps).get('station_nonce', '')
            import base64
            engage = hashlib.sha256(base64.b64decode(sn)).hexdigest() == self.commit
            self.recu.append(('engagement tenu', engage))
            self.code = code_appairage(self.fp, self.pub, sn, HUB_NONCE)
            return jrep(200, {'code': c.get('code_rendu', self.code), 'state': 'pending'})
        if chemin == '/api/v1/pairing/pr1.banc' and methode == 'GET':
            etat = self.polls.pop(0) if len(self.polls) > 1 else self.polls[0]
            v = {'state': etat, 'code': self.code, 'decided_by': 'admin', 'reason': 'base connue'}
            if etat == 'accepted':
                v['hub'] = dict({'ca_pem': self.ca, 'update_signing_key': 'ed25519:' + 'A' * 43 + '=',
                                 'token': 'st1.banc.jeton', 'mountpoint': 'BANC0', 'caster_port': 2102,
                                 'bases': [{'pipeline': 'base', 'mountpoint': 'BANC0', 'token': 'st1.banc.jeton',
                                            'source_user': 'src', 'source_password': 'secret-src'}]},
                                **c.get('liaison', {}))
            return jrep(200, v)
        if chemin == '/api/v1/pairing/pr1.banc/confirm':
            return c.get('confirmation', jrep(200, {'state': 'done'}))
        if chemin == '/api/v1/pairing/pr1.banc/withdraw':
            return jrep(200, {'state': 'cancelled'})
        return jrep(404, {'code': 'not_found', 'error': 'x'})


CODE = re.compile(rb'"code":"[0-9A-HJKMNP-TV-Z]{4}-[0-9A-HJKMNP-TV-Z]{4}"')


# Contrat 20. Ne pas modifier le relevé Rust : l'ouverture durable remplace
# la découverte, la réponse est l'état de la démarche, y compris pour un arrêt.
LIAISON = 'liaison en un clic'
URL_HUB = 'https://127.0.0.1:<port>'
URL_ABSENTE = 'https://127.0.0.1:1'
DECISION = {'decided_at': None, 'decided_by': 'admin', 'message': None, 'reason': 'base connue'}
INDISPONIBLE = 'Hub injoignable. La Station réessaiera automatiquement.'
INJOIGNABLE = INDISPONIBLE + ' Vérifiez aussi l’adresse et le port HTTPS des Stations.'
DEMANDE_VIDE = 'cocher au moins un récepteur branché'


def erreur(statut, code, texte, reprise=False, detail=None):
    v = dict(code=code, error=texte, retryable=reprise, request_id=None, retry_after_s=None)
    if detail:
        v['detail'] = detail
    return statut, 'application/json', v


def etat_liaison(etat, message='', decision=False, url=URL_HUB, code=None):
    sauve = etat in ('confirming', 'done')
    if code is None:
        code = {'cancelled': 'cancelled', 'error': 'bad_reply', 'waiting': 'retry', 'confirming': 'retry'}.get(etat, '')
    v = dict(state=etat, message=message, message_code=code, automatic=False,
             url=url, pipelines=['base'], poll_s=3, legacy=False, verified=False, saved=sauve)
    if sauve:
        v['restart_in_s'] = 2
    if decision:
        v['decision'] = DECISION
    return 200, 'application/json', v


# (Réponse exacte à l'ouverture du Rust, état attendu aux trois lectures du C).
REFUS_HUB = {
    'appairage-occupe': (
        erreur(429, 'hub_busy', "trop de demandes en attente sur le hub : attendre quelques minutes ou les faire refuser par l'opérateur", True),
        etat_liaison('waiting', 'Trop de demandes en attente sur le hub. Attendez ou faites-les refuser par l’opérateur.', code='rate_limit')),
    'appairage-ferme': (
        erreur(502, 'hub_refused', "Le hub n'accepte pas de demande d'appairage pour l'instant : demander à son administrateur d'ouvrir l'appairage des stations.",
               True, 'appairage refusé (HTTP 403)'),
        etat_liaison('error', 'Vérifiez le nom du hub et le port HTTPS des Stations avec l’exploitant.', code='https')),
    'appairage-illisible': (
        erreur(502, 'hub_not_found', "Un serveur répond à cette adresse, mais pas comme un Hub de RTK Community. Vérifier l'adresse et le port.",
               False, "réponse d'appairage illisible"),
        etat_liaison('error', 'Réponse d’appairage illisible.')),
    'appairage-empreinte': (
        erreur(502, 'hub_certificate', "Le hub a répondu, mais son certificat ne correspond pas à l'adresse saisie. Utiliser l'adresse exacte indiquée par le hub (le nom ou l'adresse IP de son certificat).",
               True, "empreinte de l'AC incohérente"),
        etat_liaison('error', 'L’empreinte de l’autorité du hub ne correspond pas.', code='identity')),
    'appairage-code': (
        erreur(502, 'hub_code_mismatch', "Le code renvoyé par le hub n'est pas celui de cette station : demande abandonnée par sécurité. Réessayer ; si cela se répète, un appareil s'intercale peut-être entre la station et le hub.",
               True, 'le code du hub ne correspond pas à cette Station'),
        etat_liaison('error', 'La réponse du hub ne correspond pas à cette Station.', code='identity')),
}
REFUS_LOCAL = {
    0: (erreur(422, 'hub_address_missing', "adresse du hub manquante : l'indiquer, par exemple 192.0.2.8 ou hub.exemple.fr"),
        erreur(422, 'hub_address_missing', 'adresse du hub manquante')),
    1: (erreur(422, 'hub_address_invalid', "pas d'identifiant ni de mot de passe dans l'adresse du hub"),
        erreur(422, 'hub_address_invalid', 'adresse du hub illisible')),
    2: (erreur(422, 'hub_address_invalid', "adresse « ftp://hub » illisible : indiquer l'adresse IP ou le nom du hub"),
        erreur(422, 'hub_address_invalid', 'adresse du hub illisible')),
    # Le C exige un récepteur avant d'ouvrir la connexion. La même adresse
    # absente, avec récepteur, est contrôlée en plus dans verifier_absent().
    3: (erreur(502, 'hub_not_found', "aucun Hub de RTK Community ne répond à « https://127.0.0.1:1 » : vérifier l'adresse (IP ou nom du hub), que le hub est allumé et que la station peut le joindre (même réseau ou tunnel)", True),
        erreur(422, 'pipeline_invalid', DEMANDE_VIDE)),
    4: (erreur(422, 'pipeline_invalid', 'chaîne inconnue'),
        erreur(422, 'pipeline_invalid', 'récepteur absent ou inconnu')),
}
APRES_ACCORD = {
    'appairage-liaison': (
        erreur(502, 'pairing_poll_failed', 'suivi indisponible ou demande expirée : jeton invalide', True),
        etat_liaison('error', 'La réponse du hub ne correspond pas à la demande.', True)),
    'appairage-bases': (
        erreur(422, 'pairing_install_refused', 'liaison non enregistrée : le hub a rendu des récepteurs inattendus'),
        etat_liaison('error', 'Liaison non enregistrée. Vérifiez les récepteurs et les réglages.', True)),
    'appairage-confirmation': (
        (202, 'application/json', {'state': 'confirmation_pending', 'saved': True}),
        etat_liaison('confirming', INDISPONIBLE, True)),
}


def ecart_reponse(nom, i):
    """Les réponses non listées gardent la comparaison entière d'origine."""
    if nom == 'appairage-refus':
        return REFUS_LOCAL.get(i)
    if nom in REFUS_HUB:
        ancien, nouveau = REFUS_HUB[nom]
        return (ancien if i == 0 else erreur(404, 'no_pairing', 'aucune demande')), nouveau
    ouverture = int(nom == 'appairage-remplacement')
    if i == ouverture:
        return ((200, 'application/json', dict(code='<code>', hub='Hub du banc', pipelines=['base'], state='pending', url=URL_HUB)),
                etat_liaison('pending'))
    if i == ouverture + (2 if nom == 'appairage-annule' else 1):
        return ((200, 'application/json', dict(code='<code>', state='pending', decision=DECISION)),
                etat_liaison('pending', decision=True))
    if nom == 'appairage-annule' and i == 3:
        return (200, 'application/json', {'state': 'cancelled'}), etat_liaison('cancelled', 'Demande annulée.', True)
    if nom == 'appairage-confirmation' and i == 3:
        return (erreur(409, 'already_saved', 'liaison enregistrée : confirmation en attente', True),
                erreur(409, 'already_saved', 'liaison enregistrée, confirmation en attente', True))
    if i == 2 and nom in APRES_ACCORD:
        return APRES_ACCORD[nom]
    if i == ouverture + 2 and nom in ('appairage', 'appairage-remplacement'):
        return ((200, 'application/json', dict(state='done', saved=True, restart_in_s=2, decision=DECISION)),
                etat_liaison('done', 'Reliée.', True))
    return None


def comparer_liaison(point, rust, c, attendus):
    if attendus is None:
        comparer(point, rust, c)
        return

    def verifier(r, obtenu, cmp):
        cmp(point + ' (ancienne procédure)', attendus[0], r)
        return attendus[1], obtenu
    JUGE.ecart(LIAISON, verifier, point, rust, c, comparer)


def requetes_liaison(nom, rust, c):
    """Le C retire les seules lectures d'annonce sur IP et ajoute deux
    champs et la version au POST. Conserver en-têtes, engagements, signatures et ordre."""
    point = nom + ' : requêtes reçues par le hub'

    def verifier(r, obtenu, cmp):
        annonces = [i for i, x in enumerate(r) if x == ['GET', '/.well-known/rtkc-hub']]
        attendu = [0, 1, 5, 6] if nom == 'appairage-annule' else [0, 1, 2, 3] if nom in (
            'appairage-remplacement', 'appairage-refus') else [0, 1]
        cmp(point + ' (annonces du Rust)', attendu, annonces)
        suite = [x for i, x in enumerate(r) if i not in annonces]
        if nom != 'appairage-refus':
            ouverture = suite[0]
            cmp(point + ' (ouverture du Rust)', ['POST', '/api/v1/pairing'], ouverture[:2])
            cmp(point + ' (sans attente ni liste)', False, 'wait' in ouverture[3] or 'pipelines' in ouverture[3])
            version = subprocess.check_output([CBIN, '--version'], text=True).strip().split()[-1]
            suite[0] = [*ouverture[:3], dict(ouverture[3], wait=True, pipelines=['base'], version=version), *ouverture[4:]]
        return suite, obtenu
    JUGE.ecart(LIAISON, verifier, point, rust, c, comparer)


def verifier_desactive(nom, binaire, prefixe, hub):
    """La chaîne inactive du scénario Rust ne doit plus lancer de demande.
    Le faux hub du scénario permet aussi de vérifier l'absence de requête."""
    st = Station(nom + '-inactif', binaire, prefixe, '', None, {})
    try:
        st.connexion()
        avant = st.fichiers()
        corps = json.dumps(dict(url=f'https://127.0.0.1:{hub.port}', pipelines=['base'])).encode()
        rep = st.http('POST', '/api/pairing/start', corps)
        comparer('chaîne désactivée refusée', REFUS_LOCAL[4][1], (rep[0], rep[1], json.loads(rep[2])))
        rep = st.http('POST', '/api/pairing/poll', b'{}')
        comparer('aucune attente sur une chaîne désactivée', erreur(404, 'no_pairing', 'aucune demande'),
                 (rep[0], rep[1], json.loads(rep[2])))
        comparer('aucune écriture sur une chaîne désactivée', True, avant == st.fichiers())
    finally:
        st.fin(False)


def verifier_absent(st):
    """Le service mémorise l'adresse correcte avant de contacter le hub,
    même injoignable. L'abandon doit rendre la main sans nouvel envoi."""
    rep = st.http('POST', '/api/pairing/start', json.dumps(dict(url=URL_ABSENTE, pipelines=['base'])).encode())
    comparer('hub absent, récepteur indiqué', etat_liaison('waiting', INJOIGNABLE, url=URL_ABSENTE, code='unreachable'),
             (rep[0], rep[1], json.loads(rep[2])))
    rep = st.http('POST', '/api/pairing/cancel', b'{}')
    comparer('abandon du hub absent', etat_liaison('cancelled', 'Demande annulée.', url=URL_ABSENTE),
             (rep[0], rep[1], json.loads(rep[2])))


def verifier_identite(nom, st, hub, debut):
    """Vérifier sur disque sans jamais produire de relevé de clé privée."""
    import base64
    import hashlib
    from cryptography.hazmat.primitives import serialization
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

    def prive(rel):
        chemin = os.path.join(st.dir, rel)
        meta = os.lstat(chemin)
        comparer(f'{nom} : fichier privé {rel}', (True, 0o600, os.geteuid(), 1),
                 (stat.S_ISREG(meta.st_mode), stat.S_IMODE(meta.st_mode), meta.st_uid, meta.st_nlink))
        with open(chemin, 'rb') as fichier:
            return fichier.read()

    for rel in ('.station-ed25519', '.station-liaison.json'):
        if not os.path.isfile(os.path.join(st.dir, rel)):
            comparer(f'{nom} : fichier privé {rel} présent', True, False)
            return
    seed = prive('.station-ed25519')
    comparer(nom + ' : taille de la clé', 32, len(seed))
    cle = Ed25519PrivateKey.from_private_bytes(seed)
    pub = cle.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)
    if nom != 'appairage-refus':
        comparer(nom + ' : clé publique de la demande', True, 'ed25519:' + base64.b64encode(pub).decode() == hub.pub)
    brut = prive('.station-liaison.json')
    with open(os.path.join(st.dir, 'station.log'), 'rb') as f:
        journal = f.read()
    comparer(nom + ' : aucun secret dans le livre ou le journal', False,
             any(x in (brut + journal) for x in (seed, seed.hex().encode(), base64.b64encode(seed), b'st1.banc.jeton', b'secret-src')))
    livre = json.loads(brut)
    origine = f'https://127.0.0.1:{hub.port}'
    confiance = nom not in ('appairage-refus', 'appairage-occupe', 'appairage-ferme', 'appairage-empreinte', 'appairage-illisible')
    recu = {'base': dict(url=origine, digest=hashlib.sha256(b'st1.banc.jeton').hexdigest(),
                         mountpoint='BANC0', proposed='BANC0', verified=False)}
    attendu = dict(trust={origine: dict(ca=hub.ca, verified=False)} if confiance else {},
                   links=recu if nom in ('appairage', 'appairage-remplacement') else {}, request=None)
    if nom in REFUS_HUB or nom in APRES_ACCORD:
        # L'arrêt et le délai éventuel survivent à la fermeture de la page.
        etat = (REFUS_HUB if nom in REFUS_HUB else APRES_ACCORD)[nom][1][2]
        demande = livre.get('request') or {}
        empreinte = demande.get('expected', '')
        comparer(nom + ' : réglages identifiés', True, bool(re.fullmatch('[a-f0-9]{64}', empreinte)))
        delai = {'appairage-occupe': 300, 'appairage-confirmation': 30}.get(nom)
        bloque = demande.get('blocked') if delai else 0
        if delai:
            comparer(nom + ' : échéance de la prochaine tentative', True,
                     isinstance(bloque, int) and debut <= bloque / 1000 - delai <= time.time())
        q = dict(url=origine, pipelines=['base'], expected=empreinte, replace=False, automatic=False,
                 blocked=bloque, state=etat['state'], stopped=etat['state'] == 'error', message=etat['message'],
                 reset_trust=False, reopened=False, message_code=etat['message_code'], id='pr1.banc' if confiance else '')
        if nom in APRES_ACCORD:
            q['decision'] = DECISION
        if nom == 'appairage-confirmation':
            q.update(id='pr1.banc', receipts=recu)
        attendu['request'] = q
    comparer(nom + ' : confiance, demande et reçus privés exacts', True, livre == attendu)


def fichiers_liaison(nom, st, contenu, installe):
    """Le C refuse les chaînes désactivées. Son entrée fichier est donc
    activée, toujours sur /dev/null. Contrôler cette seule différence dans
    la configuration et sa copie avant comparaison, puis les trois nouveaux
    noms privés. Le juge d'origine compare encore chaque octet et mode."""
    actif = b'[[pipeline]]\nid = "base"\nenabled = true\n'
    inactif = actif.replace(b'true', b'false')
    for rel in (['station.toml', '<copie>'] if installe else ['station.toml']):
        v = contenu.get(rel, [])
        comparer(f'{nom} : chaîne active dans {rel}', [1], [brut.count(actif) for _, brut in v])
        contenu[rel] = [(mode, brut.replace(actif, inactif, 1)) for mode, brut in v]
    if not installe:
        return contenu
    repertoire = os.path.join(st.dir, 'secrets')
    noms_reels = sorted(x for x in os.listdir(repertoire) if x.startswith('liaison-'))
    source = 'base-127_0_0_1-banc0'
    ca = next((x for x in noms_reels if re.fullmatch(r'liaison-[0-9a-f]{32}-ca\.pem', x)), '')
    token = ca.removesuffix('ca.pem') + 'token'
    prefixe = 'liaison-source-' + source
    publication = next((x for x in noms_reels if re.fullmatch(re.escape(prefixe) + '-[0-9a-f]{32}', x)), '')
    comparer(nom + ' : suffixes privés', True, bool(ca and publication))
    comparer(nom + ' : noms privés', sorted([ca, token, publication]), noms_reels)
    with open(os.path.join(st.dir, 'station.toml'), 'rb') as f:
        config = f.read()
    for cle, rel in [('ca_file', ca), ('token_file', token), ('password_file', publication)]:
        comparer(f'{nom} : référence {cle}', 1, config.count(f'{cle} = "secrets/{rel}"'.encode()))
    chemins = {'secrets/liaison-<hex>-ca.pem': 'secrets/pairing-<hex>-ca.pem',
               'secrets/liaison-<hex>-token': 'secrets/pairing-<hex>-token',
               'secrets/' + prefixe + '-<hex>': 'secrets/caster-' + source}
    for nouveau, ancien in chemins.items():
        comparer(nom + ' : nouveau nom ' + nouveau, (True, False), (nouveau in contenu, ancien in contenu))
        if nouveau in contenu:
            contenu[ancien] = contenu.pop(nouveau)
        contenu['station.toml'] = remplacer_n(contenu['station.toml'], nouveau, ancien)
    return contenu


def scenario_appairage(nom, conduite, requetes, extra='', sortie=False):
    if SEULS and nom not in SEULS:
        return
    print(f'— scénario {nom}')
    res = {}
    for qui, binaire, prefixe in (('rust', RUST, []), ('c', CBIN, PREFIXE)):
        actuel = not JUGE.geler and (qui == 'c' or JUGE.rejeu)
        hub = HubAppairage(conduite)
        if actuel and nom == 'appairage-refus':
            with JUGE.controles(LIAISON):
                verifier_desactive(f'{nom}-{qui}', binaire, prefixe, hub)
        debut = time.time()
        st = Station(f'{nom}-{qui}', binaire, prefixe, extra, None, {}, chaine_active=actuel)
        st.ports.append(str(hub.port))
        st.connexion()
        rep = []
        suivi = False
        for methode, chemin, corps in requetes:
            corps = corps.replace(b'HUBPORT', str(hub.port).encode()) if corps else corps
            # Le premier GET signé et le suivant sont espacés de 3 secondes.
            # Après écriture, les dernières lectures locales précèdent la relance.
            if actuel and suivi and chemin == '/api/pairing/poll':
                time.sleep(3.1)
            s_, ct, b = st.http(methode, chemin, corps)
            if actuel and s_ == 200:
                suivi = json.loads(b).get('state') in ('pending', 'waiting')
            if not actuel:
                b = CODE.sub(b'"code":"<code>"', b)
            rep.append((s_, ct, corps_reponse(st, b, s_, ct)))
        if actuel and nom == 'appairage-refus':
            with JUGE.controles(LIAISON):
                verifier_absent(st)
        code = st.fin(sortie)
        recu = json.loads(st.masquer(json.dumps(hub.recu, ensure_ascii=False)).decode())
        fichiers = st.fichiers()
        if actuel:
            with JUGE.controles(LIAISON):
                verifier_identite(nom, st, hub, debut)
                fichiers = fichiers_liaison(nom, st, fichiers, sortie)
        res[qui] = (rep, recu, code, fichiers, st.lire('hub-derniere-adresse.txt'))
        hub.l.close()
    (r1, q1, c1, f1, d1), (r2, q2, c2, f2, d2) = res['rust'], res['c']
    for i, (a, b) in enumerate(zip(r1, r2)):
        comparer_liaison(f'{nom} : réponse {i} ({requetes[i][1]})', a, b, ecart_reponse(nom, i))
    requetes_liaison(nom, q1, q2)
    comparer(f'{nom} : sortie', c1, c2)
    comparer(f'{nom} : fichiers', sorted(f1), sorted(f2))
    _, _, f1, cmp_n = comparer_noms(nom, [], [], [], [], f1, f2)
    for k in sorted(set(f1) & set(f2)):
        cmp_n(f'{nom} : fichier {k}', f1[k], f2[k])
    adresses = ('2', URL_ABSENTE.encode()) if nom == 'appairage-refus' else ((URL_HUB + '\n').encode(), URL_HUB.encode())
    comparer_liaison(f'{nom} : dernière adresse', d1, d2, adresses)


def appairages():
    url = b'{"url":"https://127.0.0.1:HUBPORT","pipeline":"base"}'
    P = lambda chemin, corps=b'{}': ('POST', chemin, corps)
    scenario_appairage('appairage', {}, [P('/api/pairing/start', url), P('/api/pairing/poll'), P('/api/pairing/poll'),
                                         P('/api/pairing/poll')], sortie=True)
    scenario_appairage('appairage-annule', {'polls': ['pending']}, [
        P('/api/pairing/start', url), P('/api/pairing/start', url), P('/api/pairing/poll'), P('/api/pairing/cancel'),
        P('/api/pairing/poll'), P('/api/pairing/cancel'), P('/api/pairing/restart'),
        P('/api/pairing/poll', b'{"code":"ancien"}'), P('/api/pairing/poll', b'{"x":1}')])
    scenario_appairage('appairage-confirmation', {'confirmation': jrep(500, {'code': 'x', 'error': 'panne'})}, [
        P('/api/pairing/start', url), P('/api/pairing/poll'), P('/api/pairing/poll'), P('/api/pairing/cancel'),
        P('/api/pairing/restart')], sortie=True)
    scenario_appairage('appairage-refus', {}, [
        P('/api/pairing/start', b'{"url":"  ","pipeline":"base"}'),
        P('/api/pairing/start', b'{"url":"https://u:p@127.0.0.1:HUBPORT"}'),
        P('/api/pairing/start', b'{"url":"ftp://hub"}'),
        P('/api/pairing/start', b'{"url":"https://127.0.0.1:1"}'),
        P('/api/pairing/start', b'{"url":"https://127.0.0.1:HUBPORT","pipeline":"zz"}'),
        P('/api/pairing/start', b'{"url":"https://127.0.0.1:HUBPORT","pipelines":[" "]}'),
        P('/api/pairing/start', b'{"url":"https://127.0.0.1:HUBPORT","pipelines":"base"}'),
        P('/api/pairing/start', b'{"url":"https://127.0.0.1:HUBPORT","autre":1}'),
        P('/api/pairing/start', b'{"pipeline":"base"}'),
        ('GET', '/api/pairing/discover', None)])
    scenario_appairage('appairage-remplacement', {}, [
        P('/api/pairing/start', url),
        P('/api/pairing/start', b'{"url":"https://127.0.0.1:HUBPORT","pipelines":["base","base"],"replace":true,"code":7}'),
        P('/api/pairing/poll'), P('/api/pairing/poll')], extra=HUB_HTTP, sortie=True)
    for nom, conduite in (('appairage-occupe', {'ouverture': jrep(429, {'code': 'too_many_requests', 'error': 'x'})}),
                          ('appairage-ferme', {'ouverture': jrep(403, {'code': 'closed', 'error': 'x'})}),
                          ('appairage-illisible', {'ouverture': jrep(201, b'pas du json')}),
                          ('appairage-empreinte', {'empreinte': 'ab' * 32}),
                          ('appairage-code', {'code_rendu': 'ABCD-EFGH'}),
                          ('appairage-liaison', {'liaison': {'token': 'pas-un-jeton'}}),
                          ('appairage-bases', {'liaison': {'bases': [{'pipeline': 'zz', 'mountpoint': 'X', 'token': 'st1.a.b'}]}})):
        scenario_appairage(nom, conduite, [P('/api/pairing/start', url), P('/api/pairing/poll'), P('/api/pairing/poll')])


def main():
    essai_noms()
    shutil.rmtree(RACINE, ignore_errors=True)
    os.makedirs(RACINE)
    pki()
    # ---- /api/settings/apply
    scenario('reglage-nom', '', None, [('POST', '/api/settings/apply', chg({'op': 'station_name', 'name': 'Nouvelle base'})),
                                       ('POST', '/api/settings/apply', chg({'op': 'station_name', 'name': 'Encore'}))])
    scenario('reglage-refus', '', None, [
        ('POST', '/api/settings/apply', chg({'op': 'caster_remove', 'pipeline': 'inconnue', 'index': 0})),
        ('POST', '/api/settings/apply', chg({'op': 'output_enable', 'pipeline': 'base', 'index': 7, 'enabled': True})),
        ('POST', '/api/settings/apply', b'{"change":'),
        ('POST', '/api/settings/apply', b'[]'),
        ('POST', '/api/settings/apply', b'{}'),
        ('POST', '/api/settings/apply', chg({'op': 'inconnu'})),
        ('POST', '/api/settings/apply', chg({'op': 'station_name', 'name': 'x'}), 'text/plain'),
        ('POST', '/api/settings/apply', chg({'op': 'caster_set', 'pipeline': 'base', 'host': 'caster.example',
                                             'port': 2101, 'mountpoint': 'NOUVEAU', 'user': 'u', 'password': 'p'}))])
    scenario('reglage-sans-session', '', None, [('POST', '/api/settings/apply', chg({'op': 'station_name', 'name': 'x'}))],
             sortie=False, connecte=False)
    scenario('reglage-hub', '', None, [('POST', '/api/settings/apply', chg({
        'op': 'hub_set', 'pipeline': 'base', 'url': 'https://hub.exemple.fr:8443/', 'token': 'st1.nouveau.jeton',
        'ca_pem': '-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----\n', 'telemetry': True}))])
    scenario('reglage-mot-de-passe', '', None, [
        ('POST', '/api/settings/apply', chg({'op': 'ui_password_set', 'password': 'nouveau-mot-de-passe', 'current': 'faux'})),
        ('POST', '/api/settings/apply', chg({'op': 'ui_password_set', 'password': 'court', 'current': 'motdepasse-du-banc'})),
        ('POST', '/api/settings/apply', chg({'op': 'ui_password_set', 'password': 'nouveau-mot-de-passe',
                                             'current': 'motdepasse-du-banc'})),
        ('GET', '/api/login', None)], sortie=False)
    # ---- /api/advice/apply
    adv = lambda v: [lambda corps: jrep(200, v)]
    scenario('conseil', HUB_HTTP, {'GET /api/v1/station/stream-advice': adv(ADVICE)}, [
        ('POST', '/api/advice/apply', json.dumps({'finding': 'msm_doublon', 'patch': {'op': 'drop_types', 'types': [1077, 1087]}}).encode())])
    scenario('conseil-refus', HUB_HTTP, {'GET /api/v1/station/stream-advice': adv(ADVICE)}, [
        ('POST', '/api/advice/apply', json.dumps({'finding': 'msm_doublon', 'patch': {'op': 'drop_types', 'types': [1077]}}).encode()),
        ('POST', '/api/advice/apply', json.dumps({'finding': 'absent', 'patch': {'op': 'drop_types', 'types': [1077]}}).encode()),
        ('POST', '/api/advice/apply', json.dumps({'finding': 'x', 'patch': {'op': 'drop_types', 'types': [1005]}}).encode()),
        ('POST', '/api/advice/apply', json.dumps({'pipeline': 'zz', 'finding': 'x', 'patch': {'op': 'drop_types', 'types': [1077]}}).encode()),
        ('POST', '/api/advice/apply', json.dumps({'finding': 'x'}).encode()),
        ('POST', '/api/advice/apply', b'{"finding":1,"patch":{}}'),
        ('POST', '/api/advice/apply', json.dumps({'finding': 'glo', 'patch': {'op': 'glonass_biases', 'value': 'aligned'}}).encode())])
    scenario('conseil-hub-500', HUB_HTTP, {'GET /api/v1/station/stream-advice': [jrep(500, b'panne')]}, [
        ('POST', '/api/advice/apply', json.dumps({'finding': 'glo', 'patch': {'op': 'glonass_biases', 'value': 'aligned'}}).encode())],
        sortie=False)
    scenario('conseil-sans-hub', '', None, [
        ('POST', '/api/advice/apply', json.dumps({'finding': 'glo', 'patch': {'op': 'glonass_biases', 'value': 'aligned'}}).encode())],
        sortie=False)
    scenario('conseil-tls', HUB_TLS, {'GET /api/v1/station/stream-advice': adv(ADVICE)}, [
        ('POST', '/api/advice/apply', json.dumps({'finding': 'glo', 'patch': {'op': 'glonass_biases', 'value': 'aligned'}}).encode())],
        tls=True)
    # ---- /api/correction/apply
    # Le faux hub n'indique ni repère ni origine de l'écart : l'utilisateur confirme (la Station Rust ignore
    # ce champ). Les refus sans confirmation : station/controle/contrat-hub.py.
    corr = lambda d=(0.1, 0.0, 0.0), **k: json.dumps(dict({'delta_enu_m': list(d), 'frame_checked': True}, **k)).encode()
    scenario('correction', HUB_HTTP, {'GET /api/v1/station/position-check': [pc()],
                                      'POST /api/v1/station/reference-change': [jrep(202, ACK)]},
             [('POST', '/api/correction/apply', corr(comment='  essai du banc  ')),
              ('POST', '/api/correction/apply', corr())])
    scenario('correction-tls', HUB_TLS, {'GET /api/v1/station/position-check': [pc()],
                                         'POST /api/v1/station/reference-change': [jrep(202, ACK)]},
             [('POST', '/api/correction/apply', corr())], tls=True)
    scenario('correction-refus', HUB_HTTP, {
        'GET /api/v1/station/position-check': [pc((0.3, 0.0, 0.0)), pc(age=4000), pc(extra={'hub_instance_id': ''}),
                                               pc(extra={'reference': {'source_generation': 4}}),
                                               jrep(404, {'code': 'no_check', 'error': 'pas de contrôle', 'retryable': False}),
                                               jrep(200, b'pas du json'), pc()],
        'POST /api/v1/station/reference-change': [jrep(202, {'accepted': False}), jrep(409, {'code': 'conflict', 'error': 'x'})]},
        [('POST', '/api/correction/apply', corr()),
         ('POST', '/api/correction/apply', corr()),
         ('POST', '/api/correction/apply', corr()),
         ('POST', '/api/correction/apply', corr()),
         ('POST', '/api/correction/apply', corr()),
         ('POST', '/api/correction/apply', corr()),
         ('POST', '/api/correction/apply', corr(pipeline='zz')),
         ('POST', '/api/correction/apply', b'{"delta_enu_m":[1,2]}'),
         ('POST', '/api/correction/apply', b'{"comment":"x"}'),
         ('POST', '/api/correction/apply', corr())], sortie=False)
    scenario('correction-sans-hub', '', None, [('POST', '/api/correction/apply', corr())], sortie=False)
    scenario('correction-hub-muet', HUB_HTTP.replace('{h}', '1'), None, [('POST', '/api/correction/apply', corr())],
             sortie=False)
    W = lambda corps: ('POST', '/api/receiver/webui/open', corps)
    scenario('relais-recepteur', '', None, [
        ('GET', '/api/receiver/webui', None), W(b'{"target":"8.8.8.8:80"}'), W(b'{"target":"192.168.3.1:22"}'),
        W(b'{"target":"pas une adresse"}'), W(b'{"target":"[fe80::1]:80"}'), W(b'{"target":"10.1.2.3:8080","minutes":5}'),
        W(b'{}'), W(b'{"target":"  "}'), W(b'{"minutes":"x"}'), W(b'{"target":"172.16.0.1:443","minutes":null}'),
        ('POST', '/api/receiver/webui/close', b'{}'), ('POST', '/api/receiver/webui/close', b'{"action":1}'),
        ('GET', '/api/receiver/webui', None)], sortie=False)
    scenario('relais-sans-session', '', None, [W(b'{}'), ('POST', '/api/receiver/webui/close', b'{}')], sortie=False,
             connecte=False)
    appairages()
    COMPTE['ecarts'] += JUGE.fin(COMPTE['ecarts'])
    print(f'banc des routes d\'écriture : {COMPTE["comparaisons"]} comparaisons, {COMPTE["ecarts"]} écarts')
    if COMPTE['ecarts']:
        sys.exit(1)
    shutil.rmtree(RACINE, ignore_errors=True)


JUGE = charger_gel().juge('appairage', globals())
main()

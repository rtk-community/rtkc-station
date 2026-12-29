"""Banc du point 5 de la tranche 2 : mise à jour manuelle de la Station (`manualupd.rs`).
L'exécutable Rust et l'exécutable C, chacun dans son dossier (même station.toml, même clé de
publication épinglée), reçoivent les mêmes requêtes : `GET /api/update` (états du dossier des
versions), `POST /api/update/upload` (connexion, manifeste absent ou faux, signature d'une autre
clé, SHA-256 donné, archive, binaire qui ne démarre pas, autre édition, mauvaise version, bascule
réussie puis arrêt avec le code 75), et la confirmation au démarrage (`confirm`, une minute de
marche saine ; archivage refusé). Sont comparés : statut, en-têtes utiles et corps, code de sortie,
arbre `bin/` et lignes `station_core::manualupd` du journal. Masqués (forme vérifiée) : dates,
UUID, la copie de l'exécutable en cours (`@exe`).

Le seul programme lancé par les stations est le faux binaire envoyé, compilé ici (`cc`) : il
répond à `--version` selon la configuration collée à sa fin. À lancer dans un espace de noms réseau
sans sortie (station-miseenroute/banc/sans-reseau).
Usage : python3 -I banc/manuelle.py <rtkc-station Rust> <rtkc-station C> [préfixe C…]"""
import base64
import hashlib
import http.client
import io
import importlib.util
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import gzip
import tarfile
import threading
import time

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives import serialization

RUST, CBIN = sys.argv[1], sys.argv[2]
PREFIXE = [shutil.which(sys.argv[3]) or sys.argv[3]] + sys.argv[4:] if len(sys.argv) > 3 else []
RACINE = f'/tmp/essai-0/smu-banc-{os.getpid():07d}'
COMPTE = {'comparaisons': 0, 'ecarts': 0}
VERROU = threading.Lock()
ENTETES = ['content-type', 'cache-control', 'allow']

FAUX_C = r'''
#include <stdio.h>
#include <string.h>
#include <unistd.h>
static char b[1 << 22];
int main(void) {
    FILE *f = fopen("/proc/self/exe", "rb");
    if (!f) return 9;
    size_t n = fread(b, 1, sizeof b, f);
    fclose(f);
    char *p = 0;
    for (size_t i = 0; i + 9 <= n; i++)
        if (!memcmp(b + i, "@@MJCFG@@", 9)) p = b + i + 9;
    if (!p || p + 2 > b + n) return 8;
    char mode = p[0];
    int code = (unsigned char)p[1];
    size_t len = (size_t)(b + n - (p + 2));
    if (mode == 's') sleep(10);
    if (mode == 'p' || mode == 's') {
        fwrite(p + 2, 1, len, stdout);
        fflush(stdout);
        return code;
    }
    return 7;
}
'''

CLE = Ed25519PrivateKey.generate()
PUB = 'ed25519:' + base64.b64encode(CLE.public_key().public_bytes(serialization.Encoding.Raw,
                                                                    serialization.PublicFormat.Raw)).decode()
AUTRE = Ed25519PrivateKey.generate()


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
            print(f'ÉCART {nom}\n  Rust : {str(a)[:2000]}\n  C    : {str(b)[:2000]}')


def verifier(nom, cond):
    with VERROU:
        COMPTE['comparaisons'] += 1
        if not cond:
            COMPTE['ecarts'] += 1
            print(f'ÉCHEC {nom}')


def port_libre():
    s = socket.socket()
    s.bind(('127.0.0.1', 0))
    p = s.getsockname()[1]
    s.close()
    return p


def arch():
    m = os.uname().machine
    return {'arm': 'armv7'}.get(m, m) + '-gnu'


def canonique(v):
    return json.dumps(v, sort_keys=True, separators=(',', ':'), ensure_ascii=False).encode()


def faux(base, texte, code=0):
    return base + b'@@MJCFG@@p' + bytes([code]) + texte


def manifeste(binaire, version='9.9.9', cle=CLE, edition='station'):
    m = {'edition': edition, 'arch': arch(), 'version': version, 'size': len(binaire),
         'sha256': hashlib.sha256(binaire).hexdigest()}
    sig = 'ed25519:' + base64.b64encode(cle.sign(canonique(m))).decode()
    return base64.b64encode(json.dumps({'manifest': m, 'signature': sig}).encode()).decode()


def archive(membres):
    # archive reproductible (en-tête gzip daté de 0) : le banc figé compare
    # l'empreinte de l'envoi d'un passage à l'autre
    b = io.BytesIO()
    with tarfile.open(fileobj=b, mode='w', format=tarfile.GNU_FORMAT) as t:
        for nom, data in membres:
            i = tarfile.TarInfo(nom)
            i.size = len(data)
            i.mode = 0o755
            t.addfile(i, io.BytesIO(data))
    return gzip.compress(b.getvalue(), mtime=0)


CONFIG = '''[station]
name = "Banc mise à jour manuelle"
{cle}

[api]
listen = "127.0.0.1:{port}"

[[pipeline]]
id = "base"
enabled = false

[[pipeline.input]]
kind = "file"
path = "/dev/null"
'''

# Récepteur débranché (série absente) : `unplugged`, donc confirmation après une minute.
DEBRANCHE = '''[station]
name = "Banc confirmation"

[api]
listen = "127.0.0.1:{port}"

[[pipeline]]
id = "base"

[[pipeline.input]]
kind = "serial"
device = "/dev/banc-absent"
baud = 115200
'''

UUID = re.compile(r'[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}')
APPLIQUE = re.compile(r'"applied_at_utc":"(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(\.\d+)?\+00:00)"')
DATE = re.compile(r'\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(\.\d+)?(Z|\+00:00)')


def masquer(s):
    s = APPLIQUE.sub('"applied_at_utc":"<date>"', s)
    s = UUID.sub('<uuid>', s)
    return DATE.sub('<date>', s)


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
    return sorted(masquer(x) for x in out)


class Station:
    def __init__(self, nom, binaire, prefixe, cle=True, fichiers=None, config=None):
        self.dir = os.path.join(RACINE, nom)
        os.makedirs(os.path.join(self.dir, 'secrets'), mode=0o700)
        self.port = port_libre()
        with open(os.path.join(self.dir, 'station.toml'), 'w') as f:
            f.write((config or CONFIG).format(port=self.port, cle=f'update_signing_key = "{PUB}"' if cle else ''))
        self.exe = open(binaire, 'rb').read()
        moi = hashlib.sha256(self.exe).hexdigest()
        self.moi = moi
        for chemin, contenu in (fichiers or {}).items():
            p = os.path.join(self.dir, chemin)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            if chemin.startswith('mode-transition/'):
                os.chmod(os.path.dirname(p), 0o700)
            if contenu is None:
                os.makedirs(p, exist_ok=True)
                continue
            with open(p, 'w') as f:
                f.write(contenu.replace('@moi', moi))
            os.chmod(p, 0o600)
        env = dict(os.environ)
        env['RUST_LOG'] = 'warn'
        # Les visiteurs du banc, sur 127.0.0.1, tiennent lieu d'appareils du réseau local.
        env['STATION_LOCAL_NETWORKS'] = '127.0.0.0/8'
        env['STATION_BASE_DIR'] = self.dir
        for k in ('STATION_ALLOWED_HOSTS', 'NOTIFY_SOCKET', 'WATCHDOG_USEC'):
            env.pop(k, None)
        self.log = open(os.path.join(self.dir, 'station.log'), 'w')
        self.proc = subprocess.Popen(prefixe + [binaire, '--config', os.path.join(self.dir, 'station.toml')], env=env,
                                     stdout=self.log, stderr=self.log, cwd=self.dir)
        fin = time.time() + 60
        while time.time() < fin:
            try:
                socket.create_connection(('127.0.0.1', self.port), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
            if self.proc.poll() is not None:
                raise SystemExit(f'{binaire} sorti (code {self.proc.poll()})')
        self.jeton = None

    def requete(self, methode, chemin, corps=None, entetes=None, cookie=True):
        c = http.client.HTTPConnection('127.0.0.1', self.port, timeout=60)
        h = {'Host': f'127.0.0.1:{self.port}', 'Origin': f'http://127.0.0.1:{self.port}'}
        if cookie and self.jeton:
            h['Cookie'] = f'rtkc_session={self.jeton}'
        h.update(entetes or {})
        try:
            c.request(methode, chemin, body=corps, headers=h)
            r = c.getresponse()
            b = r.read()
            hs = {}
            for k, v in r.getheaders():
                k = k.lower()
                if k in ENTETES:
                    hs.setdefault(k, []).append(v)
                if k == 'set-cookie':
                    m = re.search(r'rtkc_session=([^;]*);', v)
                    if m:
                        self.jeton = m.group(1)
            return r.status, hs, b
        except (ConnectionError, http.client.HTTPException, socket.timeout) as e:
            return -1, {}, type(e).__name__.encode()
        finally:
            c.close()

    def connecter(self):
        return self.requete('POST', '/api/login/setup', b'{"password":"motdepasse-du-banc"}',
                            {'Content-Type': 'application/json'})[0]

    def journal(self):
        st, _, b = self.requete('GET', '/api/system/logs?n=500')
        try:
            return [masquer(x['message']) for x in json.loads(b)['lines'] if x.get('target') == 'station_core::manualupd']
        except (ValueError, KeyError, TypeError):
            return [f'journal illisible ({st})']

    def arreter(self):
        if self.proc.poll() is None:
            self.proc.send_signal(signal.SIGTERM)
            try:
                self.proc.wait(30)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        return self.proc.returncode

    def bin(self):
        d = os.path.join(self.dir, 'bin')
        return [x.replace(self.moi, '<moi>') for x in arbre(d, self.exe)] if os.path.isdir(d) else None


def forme(b):
    try:
        return ('json', json.loads(masquer(b.decode())))
    except (ValueError, UnicodeDecodeError):
        return ('octets', b)


def appel(paire, nom, methode, chemin, corps=None, entetes=None, cookie=True):
    r = [s.requete(methode, chemin, corps, entetes, cookie) for s in paire]
    if os.environ.get('BANC_VERBEUX'):
        print(r[0][0], r[1][0], nom, r[0][2][:200])
    comparer(f'{nom} : statut', r[0][0], r[1][0])
    comparer(f'{nom} : en-têtes', r[0][1], r[1][1])
    comparer(f'{nom} : corps', forme(r[0][2]), forme(r[1][2]))
    return r


def paire(nom, cle=True, fichiers=None, config=None):
    return [Station(f'{nom}-r', RUST, [], cle, fichiers, config), Station(f'{nom}-c', CBIN, PREFIXE, cle, fichiers, config)]


def scenario_etat():
    """GET /api/update selon l'état du dossier des versions."""
    etats = [
        ('vide', {}),
        ('marqueurs', {'bin/pending.json': '{"origin":"manual","version":"9.9.9"}',
                       'bin/rollback.json': '{"update_id":4,"reason":"x"}',
                       'bin/history/a-pending.json': '{}', 'bin/history/b-rollback.json': '{}',
                       'bin/history/note.txt': 'x', 'bin/history/d.json': None}),
        ('historique-fichier', {'bin/history': 'x'}),
    ]
    for nom, fichiers in etats:
        p = paire(f'etat-{nom}', fichiers=fichiers)
        for s in p:
            b = os.path.join(s.dir, 'bin')
            if nom == 'marqueurs':
                os.symlink('9.9.9-abcdef01', os.path.join(b, 'current'))
                os.symlink('system-1', os.path.join(b, 'previous'))
                for k, n in enumerate(sorted(os.listdir(os.path.join(b, 'history')))):
                    os.utime(os.path.join(b, 'history', n), (1_700_000_000 + k, 1_700_000_000 + k))
        appel(p, f'état {nom}', 'GET', '/api/update', cookie=False)
        appel(p, f'état {nom} (HEAD)', 'HEAD', '/api/update', cookie=False)
        appel(p, f'état {nom} (POST)', 'POST', '/api/update', b'', cookie=False)
        for s in p:
            s.arreter()


def scenario_envois(base):
    """Envois refusés, puis la bascule réussie (arrêt avec le code 75)."""
    p = paire('envois')
    bon = faux(base, 'Station de RTK Community 9.9.9\n'.encode())
    O = {'Content-Type': 'application/octet-stream'}
    # Le refus sans session reste exigé lorsque la requête est relayée.
    appel(p, 'envoi sans connexion', 'POST', '/api/update/upload', bon,
          dict(O, **{'x-update-manifest': manifeste(bon), 'Forwarded': 'for=127.0.0.1'}), cookie=False)
    for s in p:
        comparer('connexion', s.connecter(), 200)
    appel(p, 'envoi sans manifeste', 'POST', '/api/update/upload', bon, O)
    appel(p, 'manifeste non base64', 'POST', '/api/update/upload', bon, dict(O, **{'x-update-manifest': 'pas*du*base64'}))
    appel(p, 'manifeste non JSON', 'POST', '/api/update/upload', bon,
          dict(O, **{'x-update-manifest': base64.b64encode(b'{x').decode()}))
    appel(p, 'manifeste trop long', 'POST', '/api/update/upload', bon,
          dict(O, **{'x-update-manifest': base64.b64encode(b' ' * 6200 + b'{}').decode()}))
    appel(p, 'manifeste vide', 'POST', '/api/update/upload', bon,
          dict(O, **{'x-update-manifest': base64.b64encode(b'{}').decode()}))
    appel(p, 'autre clé', 'POST', '/api/update/upload', bon, dict(O, **{'x-update-manifest': manifeste(bon, cle=AUTRE)}))
    appel(p, 'autre édition', 'POST', '/api/update/upload', bon,
          dict(O, **{'x-update-manifest': manifeste(bon, edition='master')}))
    h = dict(O, **{'x-update-manifest': manifeste(bon)})
    appel(p, 'SHA-256 faux', 'POST', '/api/update/upload?sha256=' + '0' * 64, bon, h)
    appel(p, 'SHA-256 illisible', 'POST', '/api/update/upload?sha256=xyz', bon, h)
    appel(p, 'corps tronqué', 'POST', '/api/update/upload', bon[:-1], h)
    appel(p, 'pas un ELF', 'POST', '/api/update/upload', b'#!/bin/sh\n', dict(O, **{'x-update-manifest': manifeste(b'#!/bin/sh\n')}))
    for texte, code, nom in [('Station de RTK Community 9.9.8\n', 0, 'autre version'), ('Station de RTK Community 9.9.9\n', 3, 'échec'),
                             ('Station de RTK Community Master 9.9.9\n', 0, 'binaire master'), ('\xff', 0, 'non UTF-8')]:
        b = faux(base, texte.encode('latin-1') if nom == 'non UTF-8' else texte.encode(), code)
        appel(p, f'--version : {nom}', 'POST', '/api/update/upload', b, dict(O, **{'x-update-manifest': manifeste(b)}))
    casse = bytearray(bon)
    casse[4] = 9
    casse = bytes(casse)
    appel(p, 'ELF qui ne démarre pas', 'POST', '/api/update/upload', casse,
          dict(O, **{'x-update-manifest': manifeste(casse)}))
    autre = bytearray(bon)
    autre[18] = 0x28
    autre = bytes(autre)
    appel(p, 'autre machine', 'POST', '/api/update/upload', autre, dict(O, **{'x-update-manifest': manifeste(autre)}))
    arch_ = archive([('pub/rtkc-station-master', b'\x7fELF' + b'm' * 30), ('pub/README', b'x')])
    appel(p, 'archive sans le binaire', 'POST', '/api/update/upload', arch_,
          dict(O, **{'x-update-manifest': manifeste(bon)}))
    appel(p, 'état après refus', 'GET', '/api/update')
    for s, x in zip(p, ('r', 'c')):
        comparer(f'aucun essai laissé ({x})', [n for n in os.listdir(os.path.join(s.dir, 'bin')) if n.startswith('.essai')], [])
    # bascule : archive de publication, SHA-256 de l'envoi donné en majuscules
    tgz = archive([('station-x86_64/rtkc-station', bon), ('station-x86_64/rtkc-station-master', b'\x7fELFm')])
    sha = hashlib.sha256(tgz).hexdigest().upper()
    appel(p, 'bascule', 'POST', f'/api/update/upload?sha256=%20{sha}%20', tgz, h)
    appel(p, 'deuxième envoi pendant l\'arrêt', 'POST', '/api/update/upload', bon, h)
    codes = []
    for s in p:
        try:
            s.proc.wait(20)
        except subprocess.TimeoutExpired:
            pass
        codes.append(s.arreter())
    comparer('code de sortie après la bascule', codes[0], codes[1])
    comparer('code de sortie : 75', codes[0], 75)
    comparer('arbre bin/ après la bascule', p[0].bin(), p[1].bin())


def scenario_sans_cle(base):
    p = paire('sans-cle', cle=False)
    for s in p:
        s.connecter()
    bon = faux(base, 'Station de RTK Community 9.9.9\n'.encode())
    appel(p, 'clé non configurée', 'POST', '/api/update/upload', bon,
          {'Content-Type': 'application/octet-stream', 'x-update-manifest': manifeste(bon)})
    for s in p:
        s.arreter()


def scenario_coupure(base):
    """Client qui coupe pendant l'essai `--version` (10 s) : la tâche est abandonnée (dossier
    d'essai laissé, comme le Rust), la porte des écritures rendue (envoi suivant traité)."""
    p = paire('coupure')
    for s in p:
        s.connecter()
    lent = base + '@@MJCFG@@s'.encode() + bytes([0]) + 'Station de RTK Community 9.9.9\n'.encode()
    h = {'Content-Type': 'application/octet-stream', 'x-update-manifest': manifeste(lent)}
    for s in p:
        c = http.client.HTTPConnection('127.0.0.1', s.port, timeout=2)
        try:
            c.request('POST', '/api/update/upload', lent, dict(h, Host=f'127.0.0.1:{s.port}',
                      Origin=f'http://127.0.0.1:{s.port}', Cookie=f'rtkc_session={s.jeton}'))
            c.getresponse()
        except (OSError, http.client.HTTPException):
            pass
        finally:
            c.close()
    time.sleep(15)
    comparer('coupure : arbre bin/', p[0].bin(), p[1].bin())
    appel(p, 'envoi après la coupure', 'POST', '/api/update/upload', lent,
          {'Content-Type': 'application/octet-stream', 'x-update-manifest': manifeste(lent, cle=AUTRE)})
    for s in p:
        s.arreter()


def scenario_confirmation(nom, fichiers):
    """`confirm` : pending.json d'origine « manual » de cet exécutable, une minute de marche."""
    p = paire(nom, fichiers=fichiers, config=DEBRANCHE)
    time.sleep(78)
    jr, jc = p[0].journal(), p[1].journal()
    comparer(f'{nom} : journal', jr, jc)
    for s in p:
        s.arreter()
    br, bc = p[0].bin(), p[1].bin()
    comparer(f'{nom} : arbre bin/', br, bc)
    with VERROU:
        print(f'  {nom} : journal {jr}, {len(br or [])} entrées dans bin/')


def scenario_programme_unique(base):
    """Programme unique (une seule Station, propre au C). Une ancienne Master, reconnue par son
    fichier de provenance (`mode-transition/legacy-edition` = « master »), se comporte comme le
    programme Rust Master (comparé), et accepte en plus le programme unique publié dans l'édition
    « station », signature, empreinte et version toujours exigées (vérifié côté C seul : le Rust
    Master le refuse, c'est l'écart voulu)."""
    rust_master = RUST + '-master'
    if not os.path.exists(rust_master):
        verifier('programme Rust Master présent à côté du programme Rust', False)
        return
    prov = {'mode-transition/legacy-edition': 'master\n'}
    O = {'Content-Type': 'application/octet-stream'}
    # banc figé, gel : la place C tient aussi le Rust, donc son programme Master
    p = [Station('unique-r', rust_master, [], True, prov),
         Station('unique-c', rust_master if JUGE.geler else CBIN, PREFIXE, True, prov)]
    appel(p, 'Master : état', 'GET', '/api/update', cookie=False)
    for s in p:
        comparer('Master : connexion', s.connecter(), 200)
    bonm = faux(base, 'Station de RTK Community Master 9.9.9\n'.encode())
    hm = dict(O, **{'x-update-manifest': manifeste(bonm, edition='master')})
    appel(p, 'Master : archive sans le binaire Master', 'POST', '/api/update/upload',
          archive([('pub/rtkc-station', bonm)]), hm)
    appel(p, 'Master : binaire Station sous manifeste Master', 'POST', '/api/update/upload',
          faux(base, 'Station de RTK Community 9.9.9\n'.encode()),
          dict(O, **{'x-update-manifest': manifeste(faux(base, 'Station de RTK Community 9.9.9\n'.encode()), edition='master')}))
    appel(p, 'Master : autre clé', 'POST', '/api/update/upload', bonm,
          dict(O, **{'x-update-manifest': manifeste(bonm, cle=AUTRE, edition='master')}))
    tgz = archive([('pub/rtkc-station-master', bonm), ('pub/rtkc-station', b'\x7fELFs')])
    appel(p, 'Master : bascule', 'POST', '/api/update/upload', tgz, hm)
    codes = []
    for s in p:
        try:
            s.proc.wait(20)
        except subprocess.TimeoutExpired:
            pass
        codes.append(s.arreter())
    comparer('Master : code de sortie après la bascule', codes[0], codes[1])
    comparer('Master : arbre bin/ après la bascule', p[0].bin(), p[1].bin())
    # Côté C seul : le programme unique publié en « station » sur une ancienne Master.
    c = Station('unique-c2', CBIN, PREFIXE, True, prov)
    verifier('unique : connexion', c.connecter() == 200)
    bon = faux(base, 'Station de RTK Community 9.9.9\n'.encode())
    st, _, b = c.requete('POST', '/api/update/upload', bon, dict(O, **{'x-update-manifest': manifeste(bon, cle=AUTRE)}))
    verifier('unique : manifeste « station » d\'une autre clé refusé', st == 422 and b'signature' in b)
    # Contenu sans nom de marque : la copie publiée renomme « Station de RTK Community », ce qui rendrait les deux
    # contenus identiques et l'essai ne prouverait plus rien.
    st, _, b = c.requete('POST', '/api/update/upload', bon,
                         dict(O, **{'x-update-manifest': manifeste(faux(base, b'contenu different du paquet envoye\n'))}))
    verifier('unique : empreinte différente du manifeste refusée', st == 422)
    autre = faux(base, 'Station de RTK Community 9.9.8\n'.encode())
    st, _, b = c.requete('POST', '/api/update/upload', autre, dict(O, **{'x-update-manifest': manifeste(autre)}))
    verifier('unique : version différente du manifeste refusée', st == 422)
    m = json.loads(base64.b64decode(manifeste(bon)))
    m['manifest']['arch'] = 'sparc-gnu'
    st, _, b = c.requete('POST', '/api/update/upload', bon,
                         dict(O, **{'x-update-manifest': base64.b64encode(json.dumps(m).encode()).decode()}))
    verifier('unique : manifeste altéré (architecture) refusé', st == 422 and b'signature' in b)
    # Paquet du programme unique : les deux noms, même fichier.
    tgz = archive([('rtkc-station-c/rtkc-station', bon), ('rtkc-station-c/rtkc-station-master', bon)])
    st, _, b = c.requete('POST', '/api/update/upload', tgz, dict(O, **{'x-update-manifest': manifeste(bon)}))
    verifier(f'unique : programme publié en « station » accepté par une ancienne Master ({st} {b[:120]!r})', st == 202)
    try:
        c.proc.wait(20)
    except subprocess.TimeoutExpired:
        pass
    verifier('unique : arrêt pour la bascule (code 75)', c.arreter() == 75)
    arb = c.bin() or []
    verifier('unique : version installée dans bin/', any(x.startswith('f 9.9.9-') and x.split()[1].endswith('/rtkc-station')
                                                        for x in arb))
    # Une Station de provenance « station » refuse toujours un manifeste « master » (comme le Rust).
    c = Station('unique-c3', CBIN, PREFIXE, True, {'mode-transition/legacy-edition': 'station\n'})
    c.connecter()
    bonm = faux(base, 'Station de RTK Community Master 9.9.9\n'.encode())
    st, _, b = c.requete('POST', '/api/update/upload', bonm, dict(O, **{'x-update-manifest': manifeste(bonm, edition='master')}))
    verifier('unique : une Station refuse le manifeste « master »', st == 422 and 'édition'.encode() in b)
    c.arreter()


def main():
    os.makedirs(RACINE)
    src = os.path.join(RACINE, 'faux.c')
    with open(src, 'w') as f:
        f.write(FAUX_C)
    subprocess.run(['cc', '-O1', '-o', os.path.join(RACINE, 'faux'), src], check=True)
    base = open(os.path.join(RACINE, 'faux'), 'rb').read()
    pend = '{"update_id":0,"origin":"manual","version":"9.9.9","sha256":"@moi","attempts":1}'
    fils = [threading.Thread(target=scenario_confirmation, args=('confirmee', {'bin/pending.json': pend})),
            threading.Thread(target=scenario_confirmation, args=('archivage-refuse', {'bin/pending.json': pend,
                                                                                      'bin/history': 'bloqué'}))]
    fils.append(threading.Thread(target=scenario_coupure, args=(base,)))
    for f in fils:
        f.start()
    scenario_etat()
    scenario_sans_cle(base)
    scenario_envois(base)
    scenario_programme_unique(base)
    for f in fils:
        f.join()
    COMPTE['ecarts'] += JUGE.fin(COMPTE['ecarts'])
    print(f'banc mise à jour manuelle (manualupd) : {COMPTE["comparaisons"]} comparaisons, {COMPTE["ecarts"]} écarts')
    if COMPTE['ecarts'] == 0:
        shutil.rmtree(RACINE, ignore_errors=True)
    sys.exit(1 if COMPTE['ecarts'] else 0)


JUGE = charger_gel().juge('majour-manuelle', globals())
main()

"""Banc du point 5 de la tranche 2 : mise à jour du firmware du récepteur depuis la page
(`POST /api/maintenance/firmware`, maintenance.rs `Maint::flash`, receiver_job.rs `flash_local`).
L'exécutable Rust et l'exécutable C, chacun avec son faux récepteur scripté sur 127.0.0.1 (banc
firmware.py), ouvrent la maintenance de la chaîne (entrée TCP vers leur faux récepteur), puis
reçoivent les mêmes envois. Sont comparés : statut, en-têtes et corps de chaque réponse, l'état
`GET /api/maintenance` (dont `flash`) jusqu'à la fin de l'opération, le journal `firmware.jsonl`
et les octets reçus par le faux récepteur. Masqués (forme vérifiée) : dates, jeton, secondes
restantes, ports.

À lancer dans un espace de noms réseau sans sortie (station-miseenroute/banc/sans-reseau).
Usage : python3 -I banc/maintfw.py <rtkc-station Rust> <rtkc-station C> [préfixe C…]"""
import http.client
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

ICI = os.path.dirname(os.path.abspath(__file__))
RUST, CBIN = sys.argv[1], sys.argv[2]
PREFIXE = sys.argv[3:]


def charger(nom, sans_main):
    src = open(os.path.join(ICI, nom), encoding='utf-8').read()
    if sans_main:
        src = src[:src.rstrip().rfind('\nmain()')]
    ns = {'__name__': 'banc_' + nom, '__file__': os.path.join(ICI, nom)}
    argv = sys.argv
    sys.argv = [nom, RUST, CBIN]
    try:
        exec(compile(src, nom, 'exec'), ns)
    finally:
        sys.argv = argv
    return ns


M = charger('majour.py', True)
F = charger('firmware.py', False)
port_libre = M['port_libre']
Sept, Uni, Faux = F['Sept'], F['Uni'], F['Faux']

RACINE = f'/tmp/essai-0/smj-mf-{os.getpid():07d}'
COMPTE = {'comparaisons': 0, 'ecarts': 0}
VERROU = threading.Lock()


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


SUF = bytes((i * 7 + 3) % 251 for i in range(5000))
ENTETE = bytearray(0xC0)
ENTETE[:4] = b'\xa5\xa4\xa3\xa2'
ENTETE[0x9C:0x9C + 5] = b'UM980'
PKG = bytes(ENTETE) + bytes((i * 13) % 251 for i in range(3000))

CONFIG = '''[station]
name = "Banc maintenance"

[api]
listen = "127.0.0.1:{port}"

[[pipeline]]
id = "base"
enabled = false

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{rx}"
'''

DATE = re.compile(r'\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(\.\d+)?Z')
ENTETES = ('content-type', 'cache-control')


def masquer(s, subs):
    for a, b in subs:
        if a.isdigit():
            # port entier seulement, jamais un morceau d'un nombre plus long (garde des chiffres des deux côtés)
            # ni d'un mot (empreinte SHA-256 du journal : « …c28380b… »)
            s = re.sub(r'(?<![0-9A-Za-z_])(?<![0-9]\.)' + a + r'(?![0-9A-Za-z_])(?!\.[0-9])', b, s)
        else:
            s = s.replace(a, b)
    s = DATE.sub('<date>', s)
    s = re.sub(r'"remaining_s":\s*\d+', '"remaining_s":"<s>"', s)
    s = re.sub(r'"(token)":\s*"[^"]*"', r'"\1":"<jeton>"', s)
    return re.sub(r'"(ready_ms|send_ms|restart_ms|menu_ms)":\d+', r'"\1":"@"', s)


class Station:
    def __init__(self, nom, binaire, prefixe, rx):
        self.dir = os.path.join(RACINE, nom)
        os.makedirs(os.path.join(self.dir, 'secrets'), mode=0o700)
        self.port = port_libre()
        self.rx = rx
        with open(os.path.join(self.dir, 'station.toml'), 'w') as f:
            f.write(CONFIG.format(port=self.port, rx=rx.port))
        env = dict(os.environ)
        env['RUST_LOG'] = 'warn'
        # Les visiteurs du banc, sur 127.0.0.1, tiennent lieu d'appareils du réseau local.
        env['STATION_LOCAL_NETWORKS'] = '127.0.0.0/8'
        env['STATION_BASE_DIR'] = self.dir
        for k in ('STATION_ALLOWED_HOSTS', 'NOTIFY_SOCKET', 'WATCHDOG_USEC'):
            env.pop(k, None)
        self.log = open(os.path.join(self.dir, 'station.log'), 'w')
        with M['LANCEMENT']:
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
        self.code = ''
        self.subs = [(self.dir, '<dir>'), (str(rx.port), '<rx>'), (str(self.port), '<port>')]

    def requete(self, methode, chemin, corps=None, entetes=None):
        c = http.client.HTTPConnection('127.0.0.1', self.port, timeout=60)
        h = {'Host': f'127.0.0.1:{self.port}', 'Origin': f'http://127.0.0.1:{self.port}'}
        if self.jeton:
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

    def forme(self, b):
        try:
            return json.loads(masquer(b.decode(), self.subs))
        except (ValueError, UnicodeDecodeError):
            return b[:300]

    def ouvrir(self):
        # Le jeton du hub du banc, quand il y en a un, est à retaper ; ignoré sinon.
        self.requete('POST', '/api/login/setup', b'{"password":"motdepasse-du-banc","proof":"st1.banc.secret"}',
                     {'Content-Type': 'application/json'})
        st, _, b = self.requete('POST', '/api/maintenance/open', b'{"pipeline":"base"}',
                                {'Content-Type': 'application/json'})
        try:
            self.code = json.loads(b)['token']
        except (ValueError, KeyError):
            self.code = ''
        return st, self.forme(b)

    def flash(self, query, corps, code=None):
        st, hs, b = self.requete('POST', f'/api/maintenance/firmware?{query}', corps,
                                 {'X-Setup-Code': self.code if code is None else code,
                                  'Content-Type': 'application/octet-stream'})
        return st, hs, self.forme(b)

    def attendre(self, duree):
        """`GET /api/maintenance` jusqu'à la fin de l'opération."""
        fin = time.time() + duree
        v = None
        while time.time() < fin:
            st, _, b = self.requete('GET', '/api/maintenance')
            v = self.forme(b)
            f = v.get('flash') if isinstance(v, dict) else None
            if not f or f.get('state') != 'running':
                break
            time.sleep(0.5)
        return v

    def journal(self):
        j = os.path.join(self.dir, 'firmware.jsonl')
        return masquer(open(j).read(), self.subs) if os.path.exists(j) else None

    def arreter(self):
        if self.proc.poll() is None:
            self.proc.send_signal(signal.SIGTERM)
            try:
                self.proc.wait(30)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        self.log.close()
        return self.proc.returncode


def scenario(nom, fabrique, etapes):
    """etapes(station) -> liste de (nom, valeur) relevés ; Rust et C en parallèle."""
    res = [None, None]

    def un(k, qui, binaire, prefixe):
        rx = Faux(fabrique)
        s = Station(f'{nom}-{qui}', binaire, prefixe, rx)
        try:
            out = etapes(s)
            out.append(('journal', s.journal()))
            s.arreter()  # code de sortie non comparé : le Rust meurt du SIGTERM, le C s'arrête proprement
            out.append(('récepteur', F['releve'](rx.rec)))
        finally:
            if s.proc.poll() is None:
                s.arreter()
            rx.stop()
        res[k] = out

    fils = [threading.Thread(target=un, args=(0, 'r', RUST, [])),
            threading.Thread(target=un, args=(1, 'c', CBIN, PREFIXE))]
    for f in fils:
        f.start()
    for f in fils:
        f.join()
    for (na, a), (_, b) in zip(res[0], res[1]):
        comparer(f'{nom} : {na}', a, b)
    with VERROU:
        fin = dict(res[0]).get('état final') or {}
        f = (fin.get('flash') if isinstance(fin, dict) else None) or {}
        r = f.get('result') or {}
        print(f'  {nom} : {len(res[0])} relevés ; flash {f.get("state")} — {str(r.get("reason"))[:90]}')


def refus(s):
    out = [('fermée', s.flash('name=a.suf&confirm=true', SUF))]
    out.append(('ouverture', s.ouvrir()))
    out.append(('jeton faux', s.flash('name=a.suf&confirm=true', SUF, code='x')))
    out.append(('sans confirmation', s.flash('name=a.suf', SUF)))
    out.append(('confirm=TRUE', s.flash('name=a.suf&confirm=TRUE', SUF)))
    out.append(('extension', s.flash('name=a.bin&confirm=true', SUF)))
    out.append(('sans nom', s.flash('confirm=true', SUF)))
    out.append(('chemin', s.flash('name=..%2Fa.suf&confirm=true', SUF)))
    out.append(('barre', s.flash('name=a%2Fb.SUF&confirm=true', SUF)))
    out.append(('vide', s.flash('name=a.suf&confirm=true', b'')))
    out.append(('trop gros', s.flash('name=a.suf&confirm=true', b'\0' * (96 * 1024 * 1024 + 1))))
    out.append(('état', s.attendre(1)))
    return out


def succes(query, corps, double=True, duree=90):
    def etapes(s):
        out = [('ouverture', s.ouvrir())]
        out.append(('envoi', s.flash(query, corps)))
        if double:
            out.append(('second envoi', s.flash(query, corps)))
            st, _, b = s.requete('POST', '/api/maintenance/close', json.dumps({'token': s.code}).encode(),
                                 {'Content-Type': 'application/json'})
            out.append(('fermeture pendant', (st, s.forme(b))))
        out.append(('état final', s.attendre(duree)))
        st, _, b = s.requete('POST', '/api/maintenance/close', json.dumps({'token': s.code}).encode(),
                             {'Content-Type': 'application/json'})
        out.append(('fermeture', (st, s.forme(b))))
        return out
    return etapes



def essai_port_entier():
    """Le port d'essai n'est remplacé que s'il est un nombre entier à lui seul : jamais un morceau
    d'un nombre plus long (port 44073 tiré dans la CI de #315, au milieu de 18446744073709551615 dans
    la réponse « sortie … inconnue » de la Station C : faux écart)."""
    comparer('masquer : port 44073 dans 18446744073709551615', 'sortie 18446744073709551615 inconnue, 127.0.0.1:<port>', masquer('sortie 18446744073709551615 inconnue, 127.0.0.1:44073', [('/tmp/sd-x', '<dir>'), ('44073', '<port>')]))
    empreinte = '"sha256":"f969dfad9215ca9e81ed57a98c28380b8052aca65df0a0c4b2b84042727c60d5"'
    comparer('masquer : port 28380 dans une empreinte SHA-256', empreinte + ',"device":"tcp:127.0.0.1:<port>"',
             masquer(empreinte + ',"device":"tcp:127.0.0.1:28380"', [('28380', '<port>')]))


def main():
    M['compter_fils_perdus'](COMPTE, VERROU)
    essai_port_entier()
    os.makedirs(RACINE)
    sept = lambda: Sept({'new_firmware': '4.15.0'}, SUF)
    s = [
        ('refus', sept, refus),
        ('sept', sept, succes('name=mosaic-x5-4.15.0.suf&confirm=true&version=4.15.0', SUF)),
        ('sept-sans-version', sept, succes('name=X.SUF&confirm=true&version=%20%E2%80%83', SUF, False)),
        ('sept-autre-version', sept, succes('name=x.suf&confirm=true&version=9.9', SUF, False)),
        ('unicore', lambda: Uni({'new_firmware': 'R4.10Build20739'}, PKG),
         succes('name=UM980_R4.10Build20739.pkg&confirm=true&version=R4.10Build20739', PKG)),
        ('unicore-sans-produit', lambda: Uni({}, PKG), succes('name=x.pkg&confirm=true', b'\0' * 300, False)),
        ('recepteur-muet', lambda: Sept({'lif': ['mute'] * 9}, SUF), succes('name=x.suf&confirm=true', SUF, False)),
    ]
    fils = [threading.Thread(target=scenario, args=a) for a in s]
    for f in fils:
        f.start()
    for f in fils:
        f.join()
    COMPTE['ecarts'] += JUGE.fin(COMPTE['ecarts'])
    print(f'banc maintenance (firmware depuis la page) : {COMPTE["comparaisons"]} comparaisons, '
          f'{COMPTE["ecarts"]} écarts')
    if COMPTE['ecarts'] == 0:
        shutil.rmtree(RACINE, ignore_errors=True)
    sys.exit(1 if COMPTE['ecarts'] else 0)


JUGE = charger_gel().juge('majour-maintfw', globals())
main()

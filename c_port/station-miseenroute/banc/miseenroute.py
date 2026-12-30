"""Banc HTTP des points 4 et 5 de la tranche 2 (maintenance du récepteur, mise en route, mises à
jour) : lance l'exécutable Rust (rtkc-station) et l'exécutable C sur 127.0.0.1, chacun dans son
dossier (même station.toml), envoie les mêmes requêtes dans le même ordre et compare statut,
en-têtes utiles et corps, puis les journaux de la page Système et les fichiers écrits. Seules les
valeurs tirées au sort (jeton), datées ou mesurées sont masquées, leur forme est vérifiée.

À lancer dans un espace de noms réseau sans sortie (`unshare -rn` puis `sans-reseau`) : aucune
connexion hors de 127.0.0.1.

Usage : python3 -I banc/miseenroute.py <rtkc-station Rust> <rtkc-station C> [préfixe C…]"""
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
import time

RUST, CBIN = sys.argv[1], sys.argv[2]
# Préfixe (valgrind…) résolu ici : certains scénarios réduisent le PATH au faux apt-get.
PREFIXE = [shutil.which(sys.argv[3]) or sys.argv[3]] + sys.argv[4:] if len(sys.argv) > 3 else []
RACINE = f'/tmp/essai-0/sm-banc-{os.getpid():07d}'
ENTETES = ['content-type', 'cache-control', 'x-content-type-options', 'allow', 'location', 'content-disposition',
           'set-cookie', 'content-length']
COMPTE = {'comparaisons': 0, 'ecarts': 0}


PORTS_RENDUS = set()


def port_libre():
    """Port libre sur 127.0.0.1, jamais rendu deux fois dans un même banc : le noyau peut redonner
    un port qu'il vient de rendre, et deux ports égaux font refuser la configuration d'une station
    (« port pris deux fois ») ou rendent vivant un port censé être mort (10/12/2026)."""
    while True:
        s = socket.socket()
        s.bind(('127.0.0.1', 0))
        p = s.getsockname()[1]
        s.close()
        if p not in PORTS_RENDUS:
            PORTS_RENDUS.add(p)
            return p


CONFIG = '''[station]
name = "Banc mise en route"

[api]
listen = "127.0.0.1:{port}"

[[pipeline]]
id = "base"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{mort}"
role = "ephemeris"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{mort}"

[[pipeline.input]]
kind = "serial"
device = "/dev/banc-absent"
baud = 460800

[[pipeline]]
id = "suspendue"
enabled = false

[[pipeline.input]]
kind = "serial"
device = "/dev/banc-suspendu"
baud = 115200

[[pipeline]]
id = "ntrip"

[[pipeline.input]]
kind = "ntrip"
host = "127.0.0.1"
port = {mort}
mountpoint = "SRC"
'''


def preparer(nom, port, mort, config=None):
    d = os.path.join(RACINE, nom)
    os.makedirs(os.path.join(d, 'secrets'), mode=0o700)
    with open(os.path.join(d, 'station.toml'), 'w') as f:
        f.write((config or CONFIG).format(port=port, mort=mort))
    return d


def lancer(binaire, dossier, port, prefixe, env_extra=None):
    env = dict(os.environ)
    env['STATION_CONFIG'] = os.path.join(dossier, 'station.toml')
    env['RUST_LOG'] = 'warn'
    for k in ('STATION_ALLOWED_HOSTS', 'NOTIFY_SOCKET', 'WATCHDOG_USEC', 'STATION_BASE_DIR'):
        env.pop(k, None)
    env.update(env_extra or {})
    log = open(os.path.join(RACINE, os.path.basename(dossier) + '.log'), 'w')
    p = subprocess.Popen(prefixe + [binaire, '--config', env['STATION_CONFIG']], env=env, stdout=log, stderr=log,
                         cwd=dossier)
    fin = time.time() + 60
    while time.time() < fin:
        try:
            socket.create_connection(('127.0.0.1', port), timeout=0.2).close()
            return p
        except OSError:
            time.sleep(0.1)
        if p.poll() is not None:
            break
    log.close()
    with open(log.name, errors='replace') as f:
        print(f.read()[-3000:])
    raise SystemExit(f'{binaire} ne répond pas sur {port} (code {p.poll()})')


def arreter(p):
    if p.poll() is None:
        p.send_signal(signal.SIGTERM)
        try:
            p.wait(30)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()


def requete(port, methode, chemin, corps=None, entetes=None):
    c = http.client.HTTPConnection('127.0.0.1', port, timeout=60)
    h = {'Host': f'127.0.0.1:{port}'}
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
        return r.status, hs, b
    except (ConnectionError, http.client.HTTPException, socket.timeout) as e:
        return -1, {}, type(e).__name__.encode()
    finally:
        c.close()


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


def verifier(nom, cond):
    COMPTE['comparaisons'] += 1
    if not cond:
        COMPTE['ecarts'] += 1
        print(f'ÉCHEC {nom}')


JETON = re.compile(r'^[ABCDEFGHJKLMNPQRSTUVWXYZ23456789]{5}-[ABCDEFGHJKLMNPQRSTUVWXYZ23456789]{5}$')
HEURE = re.compile(r'^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ$')


def masque(v):
    """Jeton, heure d'ouverture et temps restant : forme vérifiée, valeur masquée."""
    if isinstance(v, dict):
        v = dict(v)
        if 'token' in v:
            verifier('forme du jeton', isinstance(v['token'], str) and JETON.match(v['token']))
            v['token'] = '<jeton>'
        if 'opened_at_utc' in v:
            verifier("forme de l'heure", isinstance(v['opened_at_utc'], str) and HEURE.match(v['opened_at_utc']))
            v['opened_at_utc'] = '<heure>'
        if 'remaining_s' in v:
            verifier('temps restant', isinstance(v['remaining_s'], int) and 1150 <= v['remaining_s'] <= 1200)
            v['remaining_s'] = '<restant>'
        if 'at_utc' in v:
            v['at_utc'] = '<heure>'
        if 'checked_unix' in v:
            t = v['checked_unix']
            verifier('heure de la simulation', isinstance(t, int) and abs(t - time.time()) < 300)
            v['checked_unix'] = '<heure>'
        return {k: masque(x) for k, x in v.items()}
    if isinstance(v, list):
        return [masque(x) for x in v]
    return v


def refus_maintenance_vide(r, c, cmp):
    """Le champ facultatif quick porte MaintOpen à trois champs. Le refus reste un 422."""
    avant = (b'Failed to deserialize the JSON body into the target type: invalid length 0, '
             b'expected struct MaintOpen with 2 elements at line 1 column 2')
    cmp('ouverture avec [] : texte exact du Rust', ('octets', avant), r)
    return ('octets', avant.replace(b'2 elements', b'3 elements')), c


class Paire:
    def __init__(self, pr, pc):
        self.pr, self.pc = pr, pc
        self.jr = self.jc = None

    def connecter(self):
        o = {'Origin': 'http://127.0.0.1:{port}', 'Content-Type': 'application/json'}
        for port, attr in ((self.pr, 'jr'), (self.pc, 'jc')):
            h = {k: v.replace('{port}', str(port)) for k, v in o.items()}
            st, hs, b = requete(port, 'POST', '/api/login/setup', b'{"password":"motdepasse-du-banc"}', h)
            for v in hs.get('set-cookie', []):
                m = re.search(r'rtkc_session=([^;]*);', v)
                if m:
                    setattr(self, attr, m.group(1))
            comparer('connexion', st, 200)

    @staticmethod
    def forme(b):
        try:
            return ('json', masque(json.loads(b)))
        except (ValueError, UnicodeDecodeError):
            return ('octets', b)

    def appel(self, nom, methode, chemin, corps=None, entetes=None, cookie=False, corps_c=None):
        """`corps_c` : corps propre au C (jeton tiré de son côté)."""
        hr, hc = dict(entetes or {}), dict(entetes or {})
        if cookie:
            hr['Cookie'] = f'rtkc_session={self.jr}'
            hc['Cookie'] = f'rtkc_session={self.jc}'
        for h, port in ((hr, self.pr), (hc, self.pc)):
            for k in list(h):
                h[k] = h[k].replace('{port}', str(port))
        sr, er, br = requete(self.pr, methode, chemin, corps, hr)
        sc, ec, bc = requete(self.pc, methode, chemin, corps if corps_c is None else corps_c, hc)
        if os.environ.get('BANC_VERBEUX'):
            print(f'{sr} {sc} {nom}')
        comparer(f'{nom} : statut', sr, sc)
        for e in (er, ec):
            e.pop('content-length', None)
            e.pop('set-cookie', None)
        comparer(f'{nom} : en-têtes', er, ec)
        if methode == 'POST' and chemin == '/api/maintenance/open' and corps == b'[]':
            JUGE.ecart('champ quick de MaintOpen', refus_maintenance_vide,
                       f'{nom} : corps', self.forme(br), self.forme(bc), comparer)
        else:
            comparer(f'{nom} : corps', self.forme(br), self.forme(bc))
        return br, bc


def paire(nom, config=None, env=None):
    pr, pc, mort = port_libre(), port_libre(), port_libre()
    dr = preparer(nom + '-rust', pr, mort, config)
    dc = preparer(nom + '-c', pc, mort, config)
    a = lancer(RUST, dr, pr, [], env)
    b = lancer(CBIN, dc, pc, PREFIXE, env)
    return Paire(pr, pc), (a, b), (dr, dc)


O = {'Origin': 'http://127.0.0.1:{port}', 'Content-Type': 'application/json'}


def jetons(br, bc):
    try:
        return json.loads(br)['token'], json.loads(bc)['token']
    except (ValueError, KeyError, TypeError):
        return 'AAAAA-AAAAA', 'AAAAA-AAAAA'


def journaux(p, nom):
    """Lignes de la maintenance dans le journal de la page Système (heure masquée)."""
    r, c = [], []
    for port, l in ((p.pr, r), (p.pc, c)):
        st, _, b = requete(port, 'GET', '/api/system/logs?n=500', None,
                           {'Cookie': f'rtkc_session={p.jr if port == p.pr else p.jc}'})
        try:
            l.extend(masque(x) for x in json.loads(b)['lines'] if x.get('target') == 'station_core::maintenance')
        except (ValueError, KeyError, TypeError):
            l.append(('illisible', st, b[:200]))
    comparer(f'{nom} : journal', r, c)
    verifier(f'{nom} : journal non vide', len(r) >= 2)


# ---- maintenance.rs ----------------------------------------------------------------------------
def scenario_maintenance():
    p, procs, _ = paire('maintenance')
    try:
        time.sleep(0.5)
        p.appel('état fermé', 'GET', '/api/maintenance')
        p.appel('état HEAD', 'HEAD', '/api/maintenance')
        p.appel('état POST', 'POST', '/api/maintenance', b'{}', O)
        p.appel('ouverture sans connexion', 'POST', '/api/maintenance/open', b'{"pipeline":"base"}', O)
        p.appel('ouverture sans Origin', 'POST', '/api/maintenance/open', b'{"pipeline":"base"}',
                {'Content-Type': 'application/json', 'Origin': 'http://ailleurs.example'})
        p.connecter()
        for k, corps in enumerate([b'', b'{', b'{}', b'[]', b'{"pipeline":1}', b'{"pipeline":"base","input":"a"}',
                                   b'{"pipeline":"base","input":-1}', b'{"pipeline":"base","input":1.5}',
                                   b'{"pipeline":"base"} x', b'{"pipeline":"inconnue"}',
                                   b'{"pipeline":"base","input":7}', b'{"pipeline":"ntrip"}',
                                   b'{"pipeline":"suspendue","input":3}']):
            p.appel(f'ouverture refusée {k} {corps!r}', 'POST', '/api/maintenance/open', corps, O, cookie=True)
        p.appel('ouverture sans type', 'POST', '/api/maintenance/open', b'{"pipeline":"base"}',
                {'Origin': 'http://127.0.0.1:{port}'}, cookie=True)
        # Chaîne suspendue : rien à mettre en pause.
        br, bc = p.appel('ouverture suspendue', 'POST', '/api/maintenance/open', b'{"pipeline":"suspendue"}', O,
                         cookie=True)
        tr, tc = jetons(br, bc)
        p.appel('état ouvert (suspendue)', 'GET', '/api/maintenance', cookie=True)
        p.appel('deuxième ouverture', 'POST', '/api/maintenance/open', b'{"pipeline":"base"}', O, cookie=True)
        p.appel('fermeture suspendue', 'POST', '/api/maintenance/close', json.dumps({'token': tr}).encode(), O,
                corps_c=json.dumps({'token': tc}).encode(), cookie=True)
        # Chaîne en service : entrée choisie, puis entrée active (première entrée de récepteur).
        br, bc = p.appel('ouverture base entrée 2', 'POST', '/api/maintenance/open',
                         b'{"pipeline":"base","input":2,"x":[1,2]}', O, cookie=True)
        tr, tc = jetons(br, bc)
        p.appel('fermeture base 2', 'POST', '/api/maintenance/close', json.dumps({'token': tr}).encode(), O,
                corps_c=json.dumps({'token': tc}).encode(), cookie=True)
        br, bc = p.appel('ouverture base éphémérides', 'POST', '/api/maintenance/open',
                         b'{"pipeline":"base","input":0}', O, cookie=True)
        tr, tc = jetons(br, bc)
        p.appel('fermeture base 1', 'POST', '/api/maintenance/close', json.dumps({'token': tr}).encode(), O,
                corps_c=json.dumps({'token': tc}).encode(), cookie=True)
        br, bc = p.appel('ouverture base', 'POST', '/api/maintenance/open', b'{"pipeline":"base","input":null}', O,
                         cookie=True)
        tr, tc = jetons(br, bc)
        p.appel('état ouvert', 'GET', '/api/maintenance', cookie=True)
        for k, corps in enumerate([b'{}', b'{"token":1}', b'{"token":"AAAAA-AAAAA"}', b'{"token":""}']):
            p.appel(f'prolongation refusée {k}', 'POST', '/api/maintenance/extend', corps, O, cookie=True)
            p.appel(f'fermeture refusée {k}', 'POST', '/api/maintenance/close', corps, O, cookie=True)
        # Jeton en minuscules, sans tiret, avec espaces : même forme comparée.
        alt = lambda t: json.dumps({'token': ' ' + t.lower().replace('-', ' ') + ' '}).encode()
        p.appel('prolongation', 'POST', '/api/maintenance/extend', alt(tr), O, corps_c=alt(tc), cookie=True)
        p.appel('prolongation sans Origin', 'POST', '/api/maintenance/extend', alt(tr),
                {'Content-Type': 'application/json'}, corps_c=alt(tc), cookie=True)
        p.appel('état après prolongation', 'GET', '/api/maintenance', cookie=True)
        p.appel('fermeture', 'POST', '/api/maintenance/close', json.dumps({'token': tr}).encode(), O,
                corps_c=json.dumps({'token': tc}).encode(), cookie=True)
        p.appel('fermeture répétée', 'POST', '/api/maintenance/close', json.dumps({'token': tr}).encode(), O,
                corps_c=json.dumps({'token': tc}).encode(), cookie=True)
        p.appel('état refermé', 'GET', '/api/maintenance', cookie=True)
        journaux(p, 'maintenance')
    finally:
        for x in procs:
            arreter(x)


# ---- osupdate.rs -------------------------------------------------------------------------------
FAUX_APT = '''#!/bin/sh
# Faux apt-get du banc : note l'appel (locale comprise), répond selon le mode.
echo "$LANG $LC_ALL $*" >> "$BANC_APT_LOG"
mode=; read -r mode < "$BANC_APT_MODE"
case "$mode" in
  echec) echo "E: Could not open lock file" >&2; echo "E: dernière ligne Σ" >&2; exit 100 ;;
  long) echo "Inst lent (2.0 Debian)" ;;
  *) printf 'NOTE: simulation\\nInst libc6 [2.36-9] (2.36-9+deb12u4 Debian:12.5/stable [arm64])\\nInst nouveau (1.0 Debian)\\nConf libc6 (x)\\n' ;;
esac
'''


def masque_os(v):
    if isinstance(v, dict) and isinstance(v.get('pending'), dict) and 'checked_unix' in v['pending']:
        t = v['pending']['checked_unix']
        verifier('heure de la simulation', isinstance(t, int) and abs(t - time.time()) < 120)
        v['pending']['checked_unix'] = '<heure>'
    return v


def scenario_os(nom, mode, service, etat=None, progres='', log='', chemin_apt=True):
    bindir = os.path.join(RACINE, 'bin-' + nom)
    os.makedirs(bindir)
    if chemin_apt:
        with open(os.path.join(bindir, 'apt-get'), 'w') as f:
            f.write(FAUX_APT)
        os.chmod(os.path.join(bindir, 'apt-get'), 0o755)
    with open(os.path.join(RACINE, 'mode-' + nom), 'w') as f:
        f.write(mode)
    unite = os.path.join(RACINE, 'unite-' + nom)
    if service:
        open(unite, 'w').close()
    pr, pc, mort = port_libre(), port_libre(), port_libre()
    dr = preparer(nom + '-rust', pr, mort)
    dc = preparer(nom + '-c', pc, mort)
    for d in (dr, dc):
        s = os.path.join(d, 'osstat')
        os.makedirs(s)
        if etat is not None:
            with open(os.path.join(s, 'state'), 'w') as f:
                f.write(etat.replace('<maintenant>', str(int(time.time()))))
            with open(os.path.join(s, 'progress'), 'w') as f:
                f.write(progres)
            with open(os.path.join(s, 'log'), 'w') as f:
                f.write(log)
    base = {'PATH': bindir, 'STATION_OS_HELPER_UNIT': unite, 'BANC_APT_MODE':
            os.path.join(RACINE, 'mode-' + nom)}
    a = lancer(RUST, dr, pr, [], dict(base, STATION_OS_STATUS_DIR=os.path.join(dr, 'osstat'),
                                       BANC_APT_LOG=os.path.join(dr, 'apt.log')))
    b = lancer(CBIN, dc, pc, PREFIXE, dict(base, STATION_OS_STATUS_DIR=os.path.join(dc, 'osstat'),
                                           BANC_APT_LOG=os.path.join(dc, 'apt.log')))
    p = Paire(pr, pc)
    try:
        for k in range(2):
            p.appel(f'{nom} : état {k}', 'GET', '/api/system/os')
        p.appel(f'{nom} : HEAD', 'HEAD', '/api/system/os')
        p.appel(f'{nom} : demande sans connexion', 'POST', '/api/system/os', b'{"action":"refresh"}', O)
        p.connecter()
        for k, corps in enumerate([b'{"action":"x"}', b'{}', b'{"action":1}', b'{"action":"upgrade"}',
                                   b'{"action":"refresh"}', b'{"action":"refresh"}']):
            p.appel(f'{nom} : demande {k} {corps!r}', 'POST', '/api/system/os', corps, O, cookie=True)
        fr, fc = (os.path.join(d, 'os', 'request') for d in (dr, dc))
        lire = lambda x: open(x, 'rb').read() if os.path.exists(x) else None
        comparer(f'{nom} : fichier de demande', lire(fr), lire(fc))
        comparer(f"{nom} : appels d'apt", lire(os.path.join(dr, 'apt.log')), lire(os.path.join(dc, 'apt.log')))
        verifier(f'{nom} : apt appelé une fois au plus', (lire(os.path.join(dr, 'apt.log')) or b'').count(b'\n') <= 1)
    finally:
        for x in (a, b):
            arreter(x)


def main():
    essai_port_libre()
    shutil.rmtree(RACINE, ignore_errors=True)
    os.makedirs(RACINE)
    try:
        scenario_os('os-absent', 'ok', False)
        scenario_os('os-echec', 'echec', True, 'done upgrade 1700000000 reboot=0',
                    'phase:update\ndlstatus:1:100:Fetched\nphase:upgrade\npmstatus:libc6:60:Configuring libc6\n')
        scenario_os('os-encours', 'ok', True, 'running upgrade <maintenant>', 'phase:update\ndlstatus:1:40:Get:1\n',
                    'Get:1 http://deb.debian.org\n\n   \nE: code ABCDE-FGHJK refusé\n' + ''.join(f'ligne {k}\n' for k in range(25)))
        scenario_os('os-interrompu', 'long', True, 'running refresh 1600000000', '', 'x' * 400 + '\n')
        scenario_os('os-sans-apt', 'ok', True, 'failed upgrade 1700000000 upgrade', 'pmerror:a:1:dpkg Σ\n', 'erreur\n',
                    chemin_apt=False)
        scenario_maintenance()
    finally:
        if not os.environ.get('BANC_GARDER'):
            shutil.rmtree(RACINE, ignore_errors=True)
    COMPTE['ecarts'] += JUGE.fin(COMPTE['ecarts'])
    print(f"banc mise en route : {COMPTE['comparaisons']} comparaisons, {COMPTE['ecarts']} écarts")
    sys.exit(1 if COMPTE['ecarts'] else 0)


JUGE = charger_gel().juge('miseenroute', globals())
main()

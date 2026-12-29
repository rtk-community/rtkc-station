"""Banc HTTP du point 6 de la tranche 2 (pilier, system, backup, agents, diag) : lance
l'exécutable Rust (rtkc-station) et l'exécutable C sur 127.0.0.1, chacun dans son dossier
(même station.toml, mêmes fichiers), envoie les mêmes requêtes dans le même ordre et compare
statut, en-têtes utiles et corps ; puis compare les fichiers écrits (sauvegardes déchiffrées par
l'oracle Rust, crate age). Seules les valeurs datées ou mesurées sur la machine sont masquées, leur
forme est vérifiée.

Usage : python3 -I banc/diag.py <rtkc-station Rust> <oracle> <rtkc-station C> [préfixe C…]

Banc figé (sortie du Rust, étape 6 ; c_port/tools/banc_gel.py) : `BANC_GEL=geler` lance la Station
Rust aux deux places, et l'oracle Rust pour les outils (clé, déchiffrement et liste des sauvegardes,
flux du contrôle de position) ; `BANC_GEL=gel` lance la Station C aux deux places, jugée point par
point contre la référence, avec les outils en C : `rtkc-station --backup-keygen |
--restore-backup | --list-backup` (sorties remises au format de l'oracle) et `flux_pilier` (port C de
`flux-pilier`, sur le simulateur du moteur C, mêmes octets que l'oracle pour un même début) :
  BANC_GEL=gel BANC_GEL_REF=… python3 -I banc/diag.py <rtkc-station C> <flux_pilier C> <rtkc-station C> [préfixe C…]"""
import hashlib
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

RUST, ORACLE, CBIN = sys.argv[1], sys.argv[2], sys.argv[3]
PREFIXE = sys.argv[4:]
GEL = os.environ.get('BANC_GEL', '')
if GEL == 'geler':
    # gel : la Station Rust tient aussi la place C (sans le préfixe, propre à la place C)
    CBIN, PREFIXE = RUST, []
RACINE = f'/tmp/essai-0/sd-banc-{os.getpid()}'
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
name = "Banc diag"

[api]
listen = "127.0.0.1:{port}"

[[pipeline]]
id = "base"

[pipeline.station]
station_id = 1234
ecef = [4201000.5, 177000.25, 4779000.75]

[pipeline.monitor]
reference = "voisine"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{mort}"

[[pipeline]]
id = "voisine"

[pipeline.station]
station_id = 1235
ecef = [4201100.5, 177100.25, 4778900.75]

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{mort}"

[[pipeline]]
id = "suspendue"
enabled = false

[pipeline.station]
station_id = 1236
ecef = [4201000.5, 177000.25, 4779000.75]

[pipeline.monitor]
reference = "base"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{mort}"

[[pipeline.output]]
kind = "ntrip"
host = "127.0.0.1"
port = {caster}
mountpoint = "BANC"
name = "banc"
password_env = "BANC_CASTER_MDP"
'''

# Caster du banc (écoute sans accepter) : le diagnostic des deux exécutables y ouvre sa connexion
# d'essai (TCP seul) ; un caster joignable lui évite d'essayer des serveurs publics (aucune
# connexion hors de 127.0.0.1).
CASTER = socket.socket()
CASTER.bind(('127.0.0.1', 0))
CASTER.listen(64)
CASTER_PORT = CASTER.getsockname()[1]


def preparer(nom, port, mort, extra='', config=None):
    d = os.path.join(RACINE, nom)
    os.makedirs(os.path.join(d, 'secrets'), mode=0o700)
    with open(os.path.join(d, 'station.toml'), 'w') as f:
        f.write((config or CONFIG).format(port=port, mort=mort, caster=CASTER_PORT) + extra)
    return d


def lancer(binaire, dossier, port, prefixe, env_extra=None):
    env = dict(os.environ)
    env['STATION_CONFIG'] = os.path.join(dossier, 'station.toml')
    env['RUST_LOG'] = 'warn'
    # Les visiteurs du banc, sur 127.0.0.1, tiennent lieu d'appareils du réseau local.
    env['STATION_LOCAL_NETWORKS'] = '127.0.0.0/8'
    env.pop('STATION_ALLOWED_HOSTS', None)
    env.pop('NOTIFY_SOCKET', None)
    env.pop('WATCHDOG_USEC', None)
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


def comparer(nom, a, b):
    COMPTE['comparaisons'] += 1
    if a != b:
        COMPTE['ecarts'] += 1
        print(f'ÉCART {nom}\n  Rust : {str(a)[:1500]}\n  C    : {str(b)[:1500]}')
        if os.environ.get('BANC_DUMP'):
            for c, x in (('rust', a), ('c', b)):
                with open(os.path.join(os.environ['BANC_DUMP'], f"ecart-{COMPTE['ecarts']}-{c}.txt"), 'w') as f:
                    f.write(x if isinstance(x, str) else
                            json.dumps(x, indent=1, ensure_ascii=False, sort_keys=True, default=repr))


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


class Paire:
    """Les deux exécutables ; `masque(chemin, valeur)` rend la forme comparée d'un corps JSON."""

    def __init__(self, pr, pc, masque=None):
        self.pr, self.pc = pr, pc
        self.masque = masque or (lambda chemin, v: v)
        self.jr = self.jc = None

    def connecter(self):
        """Mot de passe choisi depuis le réseau local, cookie de session gardé de chaque côté."""
        o = {'Origin': 'http://127.0.0.1:{port}', 'Content-Type': 'application/json'}
        for port, attr in ((self.pr, 'jr'), (self.pc, 'jc')):
            h = {k: v.replace('{port}', str(port)) for k, v in o.items()}
            st, hs, b = requete(port, 'POST', '/api/login/setup', b'{"password":"motdepasse-du-banc"}', h)
            for v in hs.get('set-cookie', []):
                m = re.search(r'rtkc_session=([^;]*);', v)
                if m:
                    setattr(self, attr, m.group(1))
            comparer('connexion', st, 200)

    def forme(self, chemin, b, port):
        try:
            v = json.loads(b)
        except (ValueError, UnicodeDecodeError):
            # journaux en texte : heure de chaque ligne masquée (forme vérifiée)
            return ('octets', sans_machine(chemin, re.sub(rb'\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3}Z', b'<heure>',
                                                          masquer_port(b, port))))
        return ('json', sans_machine(chemin, self.masque(chemin, v)))

    def appel(self, nom, methode, chemin, corps=None, entetes=None, longueur=True, cookie=False):
        hr = dict(entetes or {})
        hc = dict(entetes or {})
        if cookie:
            hr['Cookie'] = f'rtkc_session={self.jr}'
            hc['Cookie'] = f'rtkc_session={self.jc}'

        for h, port in ((hr, self.pr), (hc, self.pc)):
            for k in list(h):
                h[k] = h[k].replace('{port}', str(port))
        sr, er, br = requete(self.pr, methode, chemin, corps, hr)
        sc, ec, bc = requete(self.pc, methode, chemin, corps, hc)
        if os.environ.get('BANC_VERBEUX'):
            print(f'{sr} {sc} {nom}')
        comparer(f'{nom} : statut', sr, sc)
        if not longueur:
            er.pop('content-length', None)
            ec.pop('content-length', None)
        for e in (er, ec):
            if 'set-cookie' in e:
                e['set-cookie'] = [re.sub(r'rtkc_session=[A-Za-z0-9_-]{43};', 'rtkc_session=<jeton>;', v)
                                   for v in e['set-cookie']]
        # écarts voulus du nom (au rejeu figé : jugés contre le relevé du Rust de la référence)
        JUGE.ecart('nom du fichier servi', lambda r, c, cmp: (r, fichier_servi(nom, r, c, cmp)),
                   f'{nom} : en-têtes', er, ec, comparer)
        fr, fc = self.forme(chemin, br, self.pr), self.forme(chemin, bc, self.pc)
        JUGE.ecart('nom servi', lambda r, c, cmp: (nom_servi(nom, r, c, cmp), c), f'{nom} : corps', fr, fc, comparer)
        return (sr, br), (sc, bc)


# ---- banc figé : ce que la machine du banc fait dire au diagnostic --------------------------------
# Côte à côte, les deux Stations lisaient la même machine au même instant. Figées (BANC_GEL), leurs
# réponses changeraient d'une machine à l'autre, et la référence décrirait la machine du gel :
# disques et montages, interfaces et serveurs DNS, noyau, système, mémoire, charge, démarrages,
# journaux du noyau et du service. Ces parties sont remplacées par « <machine> » aux deux temps
# (déclaré dans station/ecarts_c.json) ; le reste (chaînes, sorties NTRIP et leurs essais, horloge,
# journaux de la station, rapport) est comparé. Leur calcul est couvert par l'oracle du diagnostic.
RESEAU_MACHINE = {'interfaces', 'route', 'dns', 'internet'}
TITRES_MACHINE = ('Interfaces réseau', 'Passerelle (route par défaut)', 'Résolution des noms (DNS)', 'Accès à Internet')
SECTIONS_MACHINE = ('## Micro-ordinateur', '## Appareils USB', '## Disques', '## Noyau : lignes utiles')


def sans_machine(chemin, v):
    """Parties lues sur la machine du banc remplacées par « <machine> » (banc figé seulement)."""
    if not GEL:
        return v
    q = chemin.split('?', 1)
    route, requete_ = q[0], (q[1] if len(q) > 1 else '')
    if route.startswith('/api/diagnostics/logs') and ('source=kernel' in requete_ or 'source=service' in requete_):
        JUGE.declarer('valeur propre à la machine', 'journaux du noyau et du service')
        if isinstance(v, dict):
            return dict(v, **{k: '<machine>' for k in ('available', 'command', 'lines', 'reason') if k in v})
        return b'<machine>'
    if route.startswith('/api/system') and isinstance(v, dict) and 'storage' in v:
        JUGE.declarer('valeur propre à la machine', 'diagnostic de la machine')
        return dict(v, os='<machine>', storage='<machine>')
    if route == '/api/diagnostics' and isinstance(v, dict) and 'host' in v:
        JUGE.declarer('valeur propre à la machine', 'diagnostic de la machine')
        v = dict(v, host='<machine>', access='<machine>')
        if isinstance(v.get('network'), dict):
            n = dict(v['network'], interfaces='<machine>', nameservers='<machine>', route_v4='<machine>',
                     route_v6='<machine>')
            n['checks'] = [{k: (x if k in ('key', 'title') else '<machine>') for k, x in c.items()}
                           if isinstance(c, dict) and c.get('key') in RESEAU_MACHINE else c for c in n.get('checks', [])]
            v['network'] = n
    return v


def rapport_sans_machine(t):
    """report.txt : lignes « Système », « Machine », états du réseau lus sur la machine (avec leurs
    causes et vérifications), sections du micro-ordinateur, de l'USB, des disques et du noyau."""
    if not GEL:
        return t
    JUGE.declarer('valeur propre à la machine', 'diagnostic de la machine')
    out, section, masque_suite = [], '', False
    for l in t.split('\n'):
        if l.startswith('## '):
            section, masque_suite = l, False
            out.append(l)
            continue
        if masque_suite and l.startswith('            '):
            continue
        masque_suite = False
        if any(section.startswith(x) for x in SECTIONS_MACHINE):
            if l.strip() and (not out or out[-1] != '<machine>'):
                out.append('<machine>')
            elif not l.strip():
                out.append(l)
            continue
        if section == '## Versions et machine' and (l.startswith('Système :') or l.startswith('Machine :')):
            out.append(l.split(':', 1)[0] + ': <machine>')
            continue
        m = re.match(r'^\[[^]]*\] (.*?) — ', l)
        if section == '## Réseau' and m and m.group(1) in TITRES_MACHINE:
            out.append(f'[<machine>] {m.group(1)} — <machine>')
            masque_suite = True
            continue
        out.append(l)
    return '\n'.join(out)


def paire(nom, extra='', env=None, masque=None, avant=None, config=None):
    """Prépare, lance les deux exécutables, rend (Paire, processus, dossiers). `avant(dossier)` :
    fichiers posés avant le lancement."""
    pr, pc, mort = port_libre(), port_libre(), port_libre()
    dr = preparer(nom + '-rust', pr, mort, extra, config)
    dc = preparer(nom + '-c', pc, mort, extra, config)
    for d in (dr, dc):
        if avant:
            avant(d)
    a = lancer(RUST, dr, pr, [], env)
    b = lancer(CBIN, dc, pc, PREFIXE, env)
    return Paire(pr, pc, masque), (a, b), (dr, dc)


# ---- pilier.rs -------------------------------------------------------------------------------
def scenario_pilier():
    p, procs, _ = paire('pilier')
    try:
        time.sleep(0.5)
        for k in range(3):
            p.appel(f'/api/pilier {k}', 'GET', '/api/pilier')
        p.appel('/api/pilier HEAD', 'HEAD', '/api/pilier')
        p.appel('/api/pilier POST', 'POST', '/api/pilier', b'{}', {'Origin': 'http://127.0.0.1:{port}',
                                                                   'Content-Type': 'application/json'})
    finally:
        for x in procs:
            arreter(x)
    # Fenêtre lue de l'environnement.
    for k, w in enumerate(['30', '5', 'abc', '-7', '9223372036854775807', '86400']):
        p, procs, _ = paire(f'pilier-fenetre-{k}', env={'STATION_PILIER_WINDOW_S': w})
        try:
            time.sleep(0.3)
            p.appel(f'/api/pilier fenêtre {w}', 'GET', '/api/pilier')
        finally:
            for x in procs:
                arreter(x)


FLUX_PILIER = '''[station]
name = "Banc pilier"

[api]
listen = "127.0.0.1:{{port}}"

[[pipeline]]
id = "rov"

[pipeline.station]
station_id = 1300
ecef = [{rov}]

[pipeline.monitor]
reference = "ref"

[[pipeline.input]]
kind = "file"
path = "{d}/rov.rtcm"
repeat = false

[[pipeline]]
id = "ref"
{ref}
[[pipeline.input]]
kind = "file"
path = "{d}/ref.rtcm"
repeat = false
'''


def masque_pilier(chemin, v):
    """Contrôle de position en marche : chiffres de la solution (époques traitées au rythme de
    chaque exécutable) remplacés par leur type ; état, note, référence, fenêtre comparés."""
    def forme(x):
        if isinstance(x, list):
            return [forme(y) for y in x]
        if isinstance(x, dict):
            return {k: forme(y) for k, y in x.items()}
        return type(x).__name__
    for c in v.get('chains', []):
        for k in ('fixed_pct', 'median_enu_m', 'last', 'jump_enu_m', 'jump_at_ms'):
            c[k] = forme(c[k])
    return v


def scenario_pilier_flux():
    """`pilier::run` branché sur `raw_tx` : deux flux RTCM rejoués (fichiers), époques appariées,
    puis note ou solution de la ligne de base, lues par `/api/pilier`."""
    d = os.path.join(RACINE, 'flux-pilier')
    os.makedirs(d)
    # début à l'heure du passage : la Station date les trames MSM (heure de la semaine) avec son
    # horloge ; flux de l'oracle Rust, ou de flux_pilier (C) au rejeu figé
    cmd = [ORACLE, d, str(int(time.time()))] if GEL == 'gel' else [ORACLE, 'flux-pilier', d, str(int(time.time()))]
    pos = subprocess.run(cmd, check=True, capture_output=True, text=True).stdout.split('\n')
    pref, prov = (', '.join(l.split()) for l in pos[:2])
    for nom, ref, attente in (('sans-position', '', lambda c: (c['note'] or '').startswith('position de')),
                              ('ligne-de-base', f'\n[pipeline.station]\nstation_id = 1301\necef = [{pref}]\n',
                               lambda c: c['last'] is not None)):
        conf = FLUX_PILIER.format(d=d, rov=prov, ref=ref)
        p, procs, _ = paire(f'pilier-flux-{nom}', config=conf, masque=masque_pilier)
        try:
            fin = time.time() + 120
            while time.time() < fin:
                vus = [json.loads(requete(port, 'GET', '/api/pilier')[2]) for port in (p.pr, p.pc)]
                if all(v['chains'] and attente(v['chains'][0]) for v in vus):
                    break
                time.sleep(0.2)
            # les deux exécutables ont reçu et apparié les deux flux (note ou solution)
            comparer(f'pilier flux {nom} : atteint', [True, True],
                     [bool(v['chains']) and attente(v['chains'][0]) for v in vus])
            # longueur masquée : les chiffres de la solution (remplacés par leur type) la font varier
            p.appel(f'/api/pilier flux {nom}', 'GET', '/api/pilier', longueur=False)
        finally:
            for x in procs:
                arreter(x)


# ---- system.rs -------------------------------------------------------------------------------
DIAG_PORTE = True
HORODATE = re.compile(r'^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3}Z$')


def masque_system(chemin, v):
    """`/api/system` : champs propres au processus (pid, chemin de l'exécutable, durée de marche,
    heure de démarrage, dossiers du banc) et capacités relevées par statvfs masqués ; forme
    vérifiée. Journaux : heure de chaque événement masquée (forme vérifiée)."""
    if chemin.startswith('/api/system/logs') and isinstance(v, dict):
        for l in v.get('lines', []):
            if isinstance(l, dict) and isinstance(l.get('at_utc'), str):
                l['at_utc'] = '<heure>' if HORODATE.match(l['at_utc']) else l['at_utc']
        return v
    if chemin == '/api/system' and isinstance(v, dict) and 'version' in v:
        v['pid'] = '<pid>' if isinstance(v.get('pid'), int) else v.get('pid')
        v['executable'] = '<exe>' if isinstance(v.get('executable'), str) else v.get('executable')
        v['uptime_s'] = '<s>' if isinstance(v.get('uptime_s'), int) and v['uptime_s'] < 600 else v.get('uptime_s')
        v['started_at_utc'] = '<date>' if re.match(r'^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ$', v.get('started_at_utc') or '') \
            else v.get('started_at_utc')
        for k in ('config', 'state_dir'):
            if isinstance(v.get(k), str):
                v[k] = re.sub(r'sd-banc-\d+/[^/]+', '<dossier>', v[k])
        lr = v.get('last_restart')
        if isinstance(lr, dict) and isinstance(lr.get('previous_exit_ms'), int):
            lr['previous_exit_ms'] = '<ms>'
        for d in (v.get('storage') or {}).get('disks', []):
            for x in d.get('volumes', []):
                for k in ('free_bytes', 'used_pct', 'total_bytes'):
                    if x.get(k) is not None:
                        x[k] = '<mesure>'
    return v


def ecouter_notify(nom):
    """Socket datagramme (NOTIFY_SOCKET) ; rend (socket, chemin)."""
    chemin = os.path.join(RACINE, f'notify-{nom}')
    s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    s.bind(chemin)
    s.settimeout(0.2)
    return s, chemin


def recus(s):
    """Datagrammes reçus. `EXIT_STATUS=…` vient des outils systemd lancés par la station
    (journalctl, systemd 254 et plus) : compté à part tant que le diagnostic n'est pas branché."""
    out = []
    while True:
        try:
            d = s.recv(4096)
        except (socket.timeout, BlockingIOError):
            return out
        if not (d.startswith(b'EXIT_STATUS=') and not DIAG_PORTE):
            out.append(d)


def scenario_system():
    env = {'RUST_LOG': 'station_core::api=warn', 'WATCHDOG_USEC': '120000000'}
    nr, cr = ecouter_notify('rust')
    nc, cc = ecouter_notify('c')
    pr, pc, mort = port_libre(), port_libre(), port_libre()
    dr = preparer('system-rust', pr, mort, '[[pipeline.output]]\nkind = "rinex"\ndir = "archives"\n')
    dc = preparer('system-c', pc, mort, '[[pipeline.output]]\nkind = "rinex"\ndir = "archives"\n')
    a = lancer(RUST, dr, pr, [], dict(env, NOTIFY_SOCKET=cr))
    b = lancer(CBIN, dc, pc, PREFIXE, dict(env, NOTIFY_SOCKET=cc))
    p = Paire(pr, pc, masque_system)
    o = {'Origin': 'http://127.0.0.1:{port}', 'Content-Type': 'application/json'}
    try:
        time.sleep(1.0)
        # sd_notify : READY=1 puis, à chaque relevé de la surveillance, WATCHDOG=1 et STATUS=….
        r1, c1 = recus(nr), recus(nc)
        comparer('sd_notify : premiers datagrammes', sorted(set(r1)), sorted(set(c1)))
        p.appel('/api/system', 'GET', '/api/system', longueur=False)
        p.appel('/api/system HEAD', 'HEAD', '/api/system', longueur=False)
        p.appel('/api/system POST', 'POST', '/api/system', b'{}', o)
        for q in ['', '?n=1', '?n=0', '?n=abc', '?n=+3', '?level=debug', '?level=error', '?level=x', '?q=RED%C3%89MARRAGE',
                  '?q=%CE%A3', '?q=%00', '?q=a%ZZ', '?q=+', '?n=5000&n=2', '?q=station_core']:
            p.appel(f'/api/system/logs {q}', 'GET', '/api/system/logs' + q)
        p.appel('/api/system/logs.txt', 'GET', '/api/system/logs.txt')
        # Alimentation et relance par une demande relayée : connexion exigée, corps lu d'abord.
        distant = dict(o, Forwarded='for=127.0.0.1')
        p.appel('power sans connexion', 'POST', '/api/system/power', b'{"action":"reboot"}', distant)
        p.appel('power sans content-type', 'POST', '/api/system/power', b'{"action":"reboot"}',
                {'Origin': 'http://127.0.0.1:{port}', 'Forwarded': 'for=127.0.0.1'})
        p.appel('power corps invalide', 'POST', '/api/system/power', b'{"action":1}', distant)
        p.appel('restart sans connexion', 'POST', '/api/system/restart', b'{}', distant)
        p.connecter()
        for corps in [b'{"action":"reboot"}', b'{"action":"poweroff"}', b'{"action":"halt"}', b'{}', b'{"action":""}',
                      b'{"action":"\xc3\xa9"}', b'{"autre":1}', b'[]', b'', b'{"action":"reboot"} x']:
            p.appel(f'power {corps!r}', 'POST', '/api/system/power', corps, o, cookie=True)
        p.appel('/api/system/logs après', 'GET', '/api/system/logs?level=debug')
        p.appel('restart corps invalide', 'POST', '/api/system/restart', b'{"action":[]}', o, cookie=True)
        p.appel('restart', 'POST', '/api/system/restart', b'{"action":"x"}', o, cookie=True)
        p.appel('/api/system/logs relance', 'GET', '/api/system/logs')
        p.appel('/api/system/logs.txt relance', 'GET', '/api/system/logs.txt', longueur=False)
        # Le programme se relance (code 76) après 2 s ; la cause est notée dans l'état.
        codes = []
        for x in (a, b):
            try:
                codes.append(x.wait(30))
            except subprocess.TimeoutExpired:
                codes.append('toujours en marche')
        comparer('relance : codes de sortie', codes[0], codes[1])
        comparer('relance : code 76', codes[0], 76)
        etats = []
        for d in (dr, dc):
            with open(os.path.join(d, 'etat-programme.json')) as f:
                e = json.load(f)
            for k in ('started_ms', 'exit_ms'):
                e[k] = '<ms>' if isinstance(e.get(k), int) else e.get(k)
            etats.append(e)
        comparer('relance : etat-programme.json', etats[0], etats[1])
        r2, c2 = recus(nr), recus(nc)
        comparer('sd_notify : datagrammes reçus', sorted(set(r1 + r2)), sorted(set(c1 + c2)))
    finally:
        for x in (a, b):
            arreter(x)
        nr.close()
        nc.close()
    # Redémarré : le démarrage précédent a été demandé ; vu dans /api/system (last_restart).
    a = lancer(RUST, dr, pr, [], env)
    b = lancer(CBIN, dc, pc, PREFIXE, env)
    try:
        p.appel('/api/system après relance', 'GET', '/api/system', longueur=False)
    finally:
        for x in (a, b):
            arreter(x)


def faux_controleur():
    """Faux contrôleur de stockage local (socket Unix privé) ; rend (dossier, socket, fil)."""
    import threading
    d = os.path.join(RACINE, 'controle')
    os.makedirs(d, mode=0o700)
    os.chmod(d, 0o700)
    chemin = os.path.join(d, 'stockage.sock')
    srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    srv.bind(chemin)
    os.chmod(chemin, 0o600)
    srv.listen(8)
    recues = []

    def servir():
        while True:
            try:
                c, _ = srv.accept()
            except OSError:
                return
            with c:
                b = b''
                while b'\n' not in b:
                    x = c.recv(4096)
                    if not x:
                        break
                    b += x
                recues.append(b)
                try:
                    req = json.loads(b)
                except ValueError:
                    continue
                cmd = req.get('command')
                ds = req.get('dataset')
                if cmd == 'storage_status':
                    rep = {"ok": True, "status": {"available": True, "phase": "idle",
                                                  "datasets": [{"id": "archives", "path": "/PRIVE"}],
                                                  "targets": [{"id": "ssd-1", "kind": "ssd", "free_bytes": 12345}]}}
                elif cmd == 'storage_preview' and ds == 'coupe':
                    continue
                elif cmd == 'storage_preview' and ds == 'deux':
                    c.sendall(b'{"ok":true}\n{"ok":true}\n')
                    continue
                elif cmd == 'storage_preview' and ds == 'gros':
                    c.sendall(b'{"ok":true,"x":"' + b'a' * 5000 + b'"}\n')
                    continue
                elif cmd == 'storage_preview' and ds == 'morceaux':
                    for part in (b'{"ok":tr', b'ue,"status":{"plan_token":"' + b'c' * 64, b'","files":1,"bytes":2}}\n'):
                        c.sendall(part)
                        time.sleep(0.05)
                    continue
                elif cmd == 'storage_preview':
                    rep = {"ok": True, "status": {"plan_token": "b" * 64, "files": 3, "bytes": 4096}}
                elif cmd == 'storage_apply':
                    rep = {"ok": True, "status": {"phase": "switching", "original_retained": True}}
                else:
                    rep = {"ok": False}
                c.sendall(json.dumps(rep).encode() + b'\n')

    t = threading.Thread(target=servir, daemon=True)
    t.start()
    return srv, chemin, recues


def scenario_stockage():
    srv, chemin, recues = faux_controleur()
    env = {'HOST_MAINTENANCE_SOCKET': chemin}
    pr, pc, mort = port_libre(), port_libre(), port_libre()
    dr = preparer('stockage-rust', pr, mort)
    dc = preparer('stockage-c', pc, mort)
    a = lancer(RUST, dr, pr, [], env)
    b = lancer(CBIN, dc, pc, PREFIXE, env)
    p = Paire(pr, pc)
    o = {'Origin': 'http://127.0.0.1:{port}', 'Content-Type': 'application/json'}
    tok = 'a' * 64
    try:
        distant = dict(o, Forwarded='for=127.0.0.1')
        p.appel('stockage sans connexion', 'POST', '/api/system/storage', b'{"request":{"command":"status"}}',
                distant)
        p.connecter()
        corps = [
            b'{"request":{"command":"status"}}', b'{"code":"X","request":{"command":"status"}}',
            b'{"code":{"a":[1,2]},"request":{"command":"status"}}', b'{"request":{"command":"status"},"autre":1}',
            b'{"request":{"command":"status","x":1}}', b'{"request":{}}', b'{}', b'{"request":null}',
            b'{"request":"status"}', b'{"request":["status"]}', b'{"request":["preview","archives","ssd-1"]}',
            b'{"request":{"command":1}}', b'{"request":{"command":"status","confirmed":"oui"}}',
            b'{"request":{"command":"status","confirmed":null}}', b'{"request":{"command":"status","dataset":null}}',
            b'{"request":{"command":"status"},"request":{"command":"status"}}',
            b'{"request":{"command":"status","command":"x"}}', b'{"request":{"command":"status"', b'{"request":{"command":"status"}',
            b'{"request":{"command":"status"},}', b'{"request":{"command":"status",}}', b'[{"command":"status"}]', b'[]',
            b'{"request":{"command":"preview","dataset":"archives","target":"ssd-1"}}',
            b'{"request":{"command":"preview","dataset":"../x","target":"ssd-1"}}',
            b'{"request":{"command":"preview","dataset":"coupe","target":"ssd-1"}}',
            b'{"request":{"command":"preview","dataset":"deux","target":"ssd-1"}}',
            b'{"request":{"command":"preview","dataset":"gros","target":"ssd-1"}}',
            b'{"request":{"command":"preview","dataset":"morceaux","target":"ssd-1"}}',
            ('{"request":{"command":"apply","plan_token":"%s","confirmed":true}}' % tok).encode(),
            ('{"request":{"command":"apply","plan_token":"%s","confirmed":false}}' % tok).encode(),
            b'{"request":{"command":"autre"}}', b'',
            b'{"request":{"command":"status","confirmed":tru}}', b'{"request":{"command":"status"}} x',
        ]
        for c in corps:
            p.appel(f'stockage {c!r}', 'POST', '/api/system/storage', c, o, cookie=True)
        p.appel('stockage sans content-type', 'POST', '/api/system/storage', corps[0], {'Origin': 'http://127.0.0.1:{port}'},
                cookie=True)
    finally:
        for x in (a, b):
            arreter(x)
        srv.close()
    # Requêtes reçues par le contrôleur : chacune deux fois (Rust puis C), identiques.
    comparer('contrôleur : requêtes reçues par paires', recues[0::2], recues[1::2])
    # Sans contrôleur déclaré, ou socket aux droits trop larges : incertain.
    for nom, env in (('sans', {}), ('droits', {'HOST_MAINTENANCE_SOCKET': '/tmp'}), ('relatif', {'HOST_MAINTENANCE_SOCKET': 'x/y'})):
        pr, pc = port_libre(), port_libre()
        dr = preparer(f'stockage-{nom}-rust', pr, mort)
        dc = preparer(f'stockage-{nom}-c', pc, mort)
        a = lancer(RUST, dr, pr, [], env)
        b = lancer(CBIN, dc, pc, PREFIXE, env)
        p = Paire(pr, pc)
        try:
            p.connecter()
            p.appel(f'stockage {nom}', 'POST', '/api/system/storage', b'{"request":{"command":"status"}}', o, cookie=True)
        finally:
            for x in (a, b):
                arreter(x)


# ---- backup.rs -------------------------------------------------------------------------------
FAUX_RCLONE = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'faux-rclone')
DATE_NOM = re.compile(r'\d{8}T\d{6}Z')


def masque_sauvegarde(v):
    """État d'une sauvegarde : heures, date dans le nom et taille (gzip de flate2 et de zlib
    différents) masquées, forme vérifiée."""
    if not isinstance(v, dict):
        return v
    v = dict(v)
    for k in ('at_utc', 'next_utc'):
        if isinstance(v.get(k), str) and (v[k] == '' or re.match(r'^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ$', v[k])):
            v[k] = '<date>' if v[k] else ''
    if isinstance(v.get('file'), str):
        v['file'] = DATE_NOM.sub('<date>', v['file'])
    if isinstance(v.get('error'), str):
        v['error'] = DATE_NOM.sub('<date>', re.sub(r'sd-banc-\d+/[^/ ]+', '<dossier>', v['error']))
    if isinstance(v.get('size'), int) and v['size'] > 0:
        v['size'] = '<taille>'
    return v


# Identifiant des sauvegardes de la Station C, posé d'avance dans le dossier d'état des deux côtés (le
# Rust ne le lit pas ; ni l'un ni l'autre ne le sauvegarde).
ID_SAUVEGARDE = '0123456789abcdef'


def purge_sauvegarde(nom, cle, keep):
    """Écart voulu (include/station/st_backup.h) : le nom de l'archive du C porte l'identifiant de la
    Station ; il n'efface pas les archives sans identifiant que son journal ne nomme pas (celles que le
    banc pose : 1 dans usb, 3 au dépôt), là où le Rust en garde `keep` en tout ; une purge du dépôt
    impossible est dite dans `error`. Outil de JUGE.ecart : les deux relevés sont vérifiés en entier
    là où ils diffèrent, puis ramenés à la même forme."""
    sans = 'rtkc-station-banc-diag-<date>.tar.gz.age'
    avec = f'rtkc-station-banc-diag-{ID_SAUVEGARDE}-<date>.tar.gz.age'

    def ramener(v):
        """Nom avec l'identifiant ramené au nom du Rust, dans toute la valeur."""
        if isinstance(v, dict):
            return {k: ramener(x) for k, x in v.items()}
        if isinstance(v, list):
            return [ramener(x) for x in v]
        return v.replace(avec, sans) if isinstance(v, str) else v

    def outil(r, c, cmp):
        titre = f'sauvegarde {nom} : {cle} (écart voulu)'
        if cle in ('état après', 'journal'):
            fc = c if cle == 'état après' else c[-1]
            cmp(f'{titre}, nom de l’archive', avec, fc.get('file'))
            if nom == 'lsf':
                fc = dict(fc)
                cmp(f'{titre}, purge impossible', 'purge du dépôt impossible : rclone lsf : lsf impossible',
                    fc.pop('error', None))
                c = fc if cle == 'état après' else c[:-1] + [fc]
            if nom == 'echec-depot' and cle == 'état après':
                # /api/status est lu ici sans session : la page ne dit pas le nom du dépôt.
                erreur = fc.get('error') or ''
                cmp(f'{titre}, nom du dépôt masqué', (1, 0), (erreur.count('•••'), erreur.count('depot:')))
                c = dict(fc, error=erreur.replace('•••', 'depot:chemin/', 1))
            return r, ramener(c)
        envoyee = nom != 'echec-depot'
        if cle == 'rclone':
            suite = (['lsf --files-only depot:chemin\n'] if envoyee else [])
            copie = 'copyto usb/{0} depot:chemin/{0}\n'
            efface = [f'deletefile depot:chemin/{sans}\n'] * (4 - keep if nom == 'ok' else 0)
            attendu = [copie.format(sans)] + suite + efface, [copie.format(avec)] + suite
        elif cle == 'usb':
            attendu = [sans] * min(2, keep), sorted([sans, avec])
        else:
            reste = {'ok': keep, 'echec-depot': 3, 'lsf': 4}[nom]
            attendu = [sans] * reste, sorted([sans] * 3 + [avec] * envoyee)
        cmp(f'{titre}, Rust', attendu[0], r)
        cmp(f'{titre}, C', attendu[1], c)
        return r, attendu[0] if c == attendu[1] else c
    return outil


# Fichiers écrits au démarrage par des modules (heure de démarrage) ou par des modules non portés
# en C (verrou du travail récepteur) : contenu masqué, ou écartés.
VOLATILS_ETAT = {'etat-programme.json', 'diag-demarrages.json'}
NON_PORTES = set()


def manifeste_verifie(d, x):
    """Entrée du MANIFEST.json : empreinte et taille vérifiées contre le fichier restauré, puis
    remplacées par « <vérifiée> » (la station.toml de la sauvegarde porte les ports et la clé publique
    tirés à chaque passage : son empreinte change d'un passage à l'autre, son contenu est comparé)."""
    q = os.path.join(d, x['path'])
    try:
        with open(q, 'rb') as f:
            b = f.read()
    except OSError:
        return x
    x = dict(x)
    if x.get('sha256') == hashlib.sha256(b).hexdigest():
        x['sha256'] = '<vérifiée>'
    if x.get('size') == len(b):
        x['size'] = '<vérifiée>'
    return x


def arbre_restaure(d):
    out = {}
    for base, dirs, noms in os.walk(d):
        dirs.sort()
        for n in sorted(noms):
            q = os.path.join(base, n)
            rel = os.path.relpath(q, d)
            if rel in NON_PORTES:
                continue
            with open(q, 'rb') as f:
                b = f.read()
            if rel == 'MANIFEST.json':
                m = json.loads(b)
                m['created_utc'] = '<date>'
                m['files'] = [dict(x, sha256='<masqué>', size='<masqué>') if x['path'] in VOLATILS_ETAT else
                              manifeste_verifie(d, x) for x in m['files'] if x['path'] not in NON_PORTES]
                b = json.dumps(m, sort_keys=True).encode()
            elif rel in VOLATILS_ETAT:
                b = b'<contenu masque>'
            out[rel] = (oct(os.stat(q).st_mode & 0o7777), b)
    return out


def erreur_anyhow(t):
    """Erreur écrite par la Station C (`Error: …` puis `Caused by:`, forme de anyhow) remise sous la
    forme `{e:#}` de l'oracle Rust (« contexte: cause »)."""
    lignes = [l for l in t.splitlines() if l.strip()]
    if not lignes or not lignes[0].startswith('Error: '):
        return t.strip()
    parts = [lignes[0][len('Error: '):]]
    parts += [re.sub(r'^\s+(\d+: )?', '', l) for l in lignes[1:] if l.strip() != 'Caused by:']
    return ': '.join(parts)


def outil_sauvegarde(genre, *args):
    """Outils de la sauvegarde, au format de l'oracle Rust (`cle`, `dechiffrer`, `lister`) : rend
    (code, sortie). Au rejeu figé (sans Rust), la Station C (`--backup-keygen`, `--restore-backup`,
    `--list-backup`) : clé publique seule, nombre de fichiers restaurés, lignes « taille chemin »,
    « erreur : … » en cas d'échec, comme l'oracle."""
    if GEL != 'gel':
        r = subprocess.run([ORACLE, genre] + list(args), capture_output=True, text=True)
        return r.returncode, r.stdout
    if genre == 'cle':
        cmd = [RUST, '--backup-keygen', args[0]]
    elif genre == 'dechiffrer':
        cmd = [RUST, '--restore-backup', args[0], '--identity', args[1], '--to', args[2]]
    else:
        cmd = [RUST, '--list-backup', args[0], '--identity', args[1]]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        return 1, f'erreur : {erreur_anyhow(r.stderr)}\n'
    if genre == 'cle':
        return 0, r.stdout.splitlines()[-1].strip() + '\n'
    if genre == 'dechiffrer':
        return 0, r.stdout.split(' ', 1)[0] + '\n'
    return 0, ''.join(' '.join(l.strip().split('  ', 1)) + '\n' for l in r.stdout.splitlines())


def scenario_sauvegarde():
    """Rust puis C, l'un après l'autre sur les mêmes ports (station.toml identiques)."""
    cle = os.path.join(RACINE, 'cle-sauvegarde.txt')
    pub = outil_sauvegarde('cle', cle)[1].strip()
    # clé tirée au hasard à chaque passage : masquée (banc figé)
    JUGE.noter('CLE_PUBLIQUE', pub)
    for nom, ctl, keep in (('ok', '', 2), ('echec-depot', 'failcopy\n', 1), ('lsf', 'faillsf\n', 1)):
        rc = os.path.join(RACINE, f'rclone-{nom}')
        port, mort = port_libre(), port_libre()
        extra = f"""
[backup]
dir = "usb"
remote = "depot:chemin/"
recipients = ["{pub}"]
keep = {keep}
"""
        vues = {}
        for cote, binaire, pre in (('rust', RUST, []), ('c', CBIN, PREFIXE)):
            d = os.path.join(rc, cote)
            os.makedirs(os.path.join(d, 'depot/chemin'))
            with open(os.path.join(d, 'ctl'), 'w') as f:
                f.write(ctl)
            for j in range(3):
                with open(os.path.join(d, f'depot/chemin/rtkc-station-banc-diag-2020010{j + 1}T000000Z.tar.gz.age'), 'w') as f:
                    f.write('x')
            dd = preparer(f'sauvegarde-{nom}-{cote}', port, mort, extra)
            usb = os.path.join(dd, 'usb')
            os.makedirs(os.path.join(dd, 'receiver'))
            os.makedirs(usb)
            with open(os.path.join(usb, 'rtkc-station-banc-diag-20200101T000000Z.tar.gz.age'), 'w') as f:
                f.write('x')
            with open(os.path.join(dd, 'secrets/jeton'), 'w') as f:
                f.write('JETON-SECRET')
            os.chmod(os.path.join(dd, 'secrets/jeton'), 0o600)
            with open(os.path.join(dd, 'receiver/config.json'), 'w') as f:
                f.write('{"a":1}')
            with open(os.path.join(dd, 'notes.txt'), 'w') as f:
                f.write('hors sauvegarde')
            # posés d'avance : le verrou du travail récepteur (receiver_job.rs, non porté) et le
            # relevé des démarrages (diag.rs) existent alors des deux côtés
            with open(os.path.join(dd, 'receiver/.job.lock'), 'w') as f:
                f.write('')
            with open(os.path.join(dd, 'diag-demarrages.json'), 'w') as f:
                f.write('[]')
            with open(os.path.join(dd, 'sauvegarde-id'), 'w') as f:
                f.write(ID_SAUVEGARDE + '\n')
            env = {'STATION_BACKUP_DELAY_S': '1', 'STATION_RCLONE': FAUX_RCLONE, 'FAUX_RCLONE_DIR': d}
            x = lancer(binaire, dd, port, pre, env)
            v = {}
            try:
                st, hs, b = requete(port, 'GET', '/api/status')
                v['état avant'] = masque_sauvegarde(json.loads(b).get('backup')) if st == 200 else st
                time.sleep(6)
                st, hs, b = requete(port, 'GET', '/api/status')
                v['état après'] = masque_sauvegarde(json.loads(b).get('backup')) if st == 200 else st
            finally:
                arreter(x)
            with open(os.path.join(dd, 'backups.jsonl')) as f:
                v['journal'] = [masque_sauvegarde(json.loads(l)) for l in f]
            v['usb'] = sorted(DATE_NOM.sub('<date>', n) for n in os.listdir(usb))
            v['depot'] = sorted(DATE_NOM.sub('<date>', n) for n in os.listdir(os.path.join(d, 'depot/chemin')))
            with open(os.path.join(d, 'rclone.log')) as f:
                v['rclone'] = [DATE_NOM.sub('<date>', re.sub(r'sd-banc-\d+/[^/ ]+', '<dossier>', l)) for l in f]
            v['envoi'] = os.path.exists(os.path.join(dd, 'sauvegardes-envoi')) and os.listdir(os.path.join(dd, 'sauvegardes-envoi'))
            # archive relue par le crate age (oracle) : listée, restaurée, comparée
            archives = [n for n in os.listdir(usb) if '2020' not in n]
            v['archives'] = len(archives)
            for a in archives:
                to = os.path.join(RACINE, f'restaure-{nom}-{cote}')
                code, sortie = outil_sauvegarde('dechiffrer', os.path.join(usb, a), cle, to)
                v['restaure'] = (sortie.strip(), arbre_restaure(to) if code == 0 else None)
                sortie = outil_sauvegarde('lister', os.path.join(usb, a), cle)[1]
                v['liste'] = [x.split(' ', 1)[1] if x.split(' ', 1)[1] in VOLATILS_ETAT | {'MANIFEST.json'} else x
                              for x in sortie.splitlines() if x.split(' ', 1)[1] not in NON_PORTES]
            vues[cote] = v
        for k in vues['rust']:
            point = f'sauvegarde {nom} : {k}'
            if k in ('état après', 'journal', 'usb', 'depot', 'rclone'):
                JUGE.ecart('purge des sauvegardes', purge_sauvegarde(nom, k, keep), point, vues['rust'][k],
                           vues['c'].get(k), comparer)
            else:
                comparer(point, vues['rust'][k], vues['c'].get(k))
    JUGE.propre_au_c(sauvegarde_nommes_c, cle, pub)


def sauvegarde_nommes_c(cle, pub):
    """Archive entière (écart voulu, include/station/st_backup.h) : fichier nommé par la configuration
    hors de secrets/, et `dir` qui est le dossier de la configuration (le Rust les omet sans le dire).
    Par la boucle, puis par --backup-now ; un fichier nommé qui n'en est pas un est signalé."""
    port, mort = port_libre(), port_libre()
    dd = preparer('sauvegarde-nommes-c', port, mort, f"""
[snmp]
listen = "127.0.0.1:{port}"
community_file = "communaute.txt"

[backup]
dir = "."
recipients = ["{pub}"]
""")
    for chemin, texte in (('communaute.txt', 'essai-communaute'), ('secrets/jeton', 'JETON-SECRET')):
        with open(os.path.join(dd, chemin), 'w') as f:
            f.write(texte)

    def relever():
        noms = sorted(n for n in os.listdir(dd) if n.endswith('.tar.gz.age'))
        sortie = outil_sauvegarde('lister', os.path.join(dd, noms[-1]), cle)[1] if noms else ''
        pris = {x.split(' ', 1)[1] for x in sortie.splitlines()}
        return len(noms), sorted(pris & {'communaute.txt', 'secrets/jeton', 'station.toml'})
    entiere = ['communaute.txt', 'secrets/jeton', 'station.toml']
    x = lancer(CBIN, dd, port, PREFIXE, {'STATION_BACKUP_DELAY_S': '1'})
    try:
        for _ in range(100):
            if relever()[0]:
                break
            time.sleep(0.2)
    finally:
        arreter(x)
    comparer('sauvegarde (C) : fichiers nommés, par la boucle', (1, entiere), relever())
    time.sleep(1.1)  # noms datés à la seconde
    cmd = PREFIXE + [CBIN, '--backup-now', '-c', os.path.join(dd, 'station.toml')]
    r = subprocess.run(cmd, capture_output=True, text=True, cwd=dd)
    comparer('sauvegarde (C) : fichiers nommés, --backup-now', (0, None, 2, entiere),
             (r.returncode, json.loads(r.stdout or '{}').get('error', 'illisible')) + relever())
    os.remove(os.path.join(dd, 'communaute.txt'))
    os.mkdir(os.path.join(dd, 'communaute.txt'))
    time.sleep(1.1)
    r = subprocess.run(cmd, capture_output=True, text=True, cwd=dd)
    comparer('sauvegarde (C) : archive incomplète signalée',
             (0, 'archive incomplète, 1 élément(s) écarté(s) : communaute.txt (pas un fichier ordinaire)'),
             (r.returncode, json.loads(r.stdout or '{}').get('error')))


# ---- agents.rs -------------------------------------------------------------------------------
def masque_agents(chemin, v):
    """Horodatages (rapport, diagnostics, événements) et nombre de pas : selon l'horloge."""
    if isinstance(v, dict):
        v = {k: masque_agents(chemin, x) for k, x in v.items()}
        if isinstance(v.get('steps'), int) and v['steps'] > 0 and 'agents' in v:
            v['steps'] = '<pas>'
        return v
    if isinstance(v, list):
        return [masque_agents(chemin, x) for x in v]
    if isinstance(v, str) and HORODATE_S.match(v):
        return '<date>'
    return v


HORODATE_S = re.compile(r'^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ$')
APPRIS = {
    'version': 1,
    'banks': {
        'base|sats': {'slots': [{'days': d, 'mean': 20.0 + k, 'var': 0.5} for k, d in enumerate([3, 1, 0, 5] * 24)],
                      'cur': [4, 20000, 42.5, 3]},
        'base|cn0': {'slots': [{'days': 4, 'mean': 44.0, 'var': 1.0}] * 96},
        'voisine|sats': {'slots': [{'days': 3, 'mean': 18.0, 'var': 2.0}] * 96},
        'vide|sats': {'slots': []},
    },
    'saved_utc': '2026-11-20T10:00:00Z',
}


def scenario_agents():
    env = {'STATION_AGENTS_STEP_S': '1'}
    cas = [('vierge', None), ('appris', json.dumps(APPRIS)), ('illisible', '{"version":'),
           ('tableau', json.dumps([2, {'base|sats': [[[3, 10, 0.5]] * 96]}]))]
    for nom, contenu in cas:
        def avant(d, contenu=contenu):
            if contenu is not None:
                with open(os.path.join(d, 'agents.json'), 'w') as f:
                    f.write(contenu)
        p, procs, dirs = paire(f'agents-{nom}', env=env, masque=masque_agents, avant=avant)
        try:
            # sous valgrind, le démarrage dure plus que le premier pas (1 s) : non comparé
            if JUGE.passer(f'/api/agents {nom} avant le premier pas', 'agents_avant_le_premier_pas', bool(PREFIXE)):
                p.appel(f'/api/agents {nom} avant le premier pas', 'GET', '/api/agents')
            time.sleep(3.5)
            for k in range(2):
                p.appel(f'/api/agents {nom} {k}', 'GET', '/api/agents')
                time.sleep(1.1)
            p.appel(f'/api/agents {nom} HEAD', 'HEAD', '/api/agents')
            p.appel(f'/api/agents {nom} POST', 'POST', '/api/agents', b'{}',
                    {'Origin': 'http://127.0.0.1:{port}', 'Content-Type': 'application/json'})
        finally:
            for x in procs:
                arreter(x)
        # mémoire relue, pas réécrite avant 10 min
        vu = []
        for d in dirs:
            try:
                with open(os.path.join(d, 'agents.json')) as f:
                    vu.append(f.read())
            except FileNotFoundError:
                vu.append(None)
        comparer(f'agents {nom} : agents.json', vu[0], vu[1])


# ---- diag.rs ---------------------------------------------------------------------------------
CLES_INSTANT = {'at_ms', 'since_ms', 'started_ms', 'last_seen_ms', 'dns_ms', 'tcp_ms', 'uptime_s', 'free_bytes',
                'used_pct', 'total_bytes', 'bps'}
MESURES = [
    (re.compile(r'joignable en \d+ ms'), 'joignable en <ms> ms'),
    (re.compile(r'le plus lent en \d+ ms'), 'le plus lent en <ms> ms'),
    (re.compile(r'en marche depuis (\d+ j \d+ h|\d+ h \d+ min|\d+ min|\d+ s)'), 'en marche depuis <durée>'),
    (re.compile(r'\d+ % utilisée'), '<n> % utilisée'),
    # Écart voulu : le C ne renvoie plus à un outil de déplacement qui n'est pas installé (h_diag.c).
    (re.compile(r'/etc/fstab \(avec nofail\) ou utiliser Déplacement SSD'), '/etc/fstab (avec nofail)'),
    (re.compile(r'-?\d+ °C'), '<n> °C'),
    (re.compile(r'\d+ % occupé'), '<n> % occupé'),
    (re.compile(r'erreur maximale \d+ ms'), 'erreur maximale <ms> ms'),
    (re.compile(r'charge \S+'), 'charge <n>'),
    (re.compile(r'\d+ Mo disponibles'), '<n> Mo disponibles'),
    (re.compile(r'sd-banc-\d+/[^/ )"]+'), '<dossier>'),
]


def masque_diag(chemin, v, cle=None):
    """Instants, durées et mesures de la machine (mémoire, température, disque, charge) : selon
    l'horloge et le relevé de chaque processus ; forme vérifiée."""
    if isinstance(v, dict):
        return {k: masque_diag(chemin, x, k) for k, x in v.items()}
    if isinstance(v, list):
        return [masque_diag(chemin, x, cle) for x in v]
    if cle in CLES_INSTANT and isinstance(v, (int, float)) and not isinstance(v, bool):
        return '<n>'
    if isinstance(v, str):
        if HORODATE_S.match(v) or HORODATE.match(v):
            return '<date>'
        for r, t in MESURES:
            v = r.sub(t, v)
    return v


def masquer_port(t, port):
    """Port d'essai remplacé par <port> dans un texte ou des octets : le port entier seulement,
    jamais un morceau d'un nombre plus long (garde des chiffres des deux côtés)."""
    if isinstance(t, (bytes, bytearray)):
        return re.sub(rb'(?<![0-9])(?<![0-9]\.)' + str(port).encode() + rb'(?![0-9])(?!\.[0-9])', b'<port>', bytes(t))
    return re.sub(r'(?<![0-9])(?<![0-9]\.)' + str(port) + r'(?![0-9])(?!\.[0-9])', '<port>', t)


# Nom servi (décision du propriétaire du 17/12/2026 : tout renommer) : le programme unique C dit
# « RTKC Station » là où le Rust dit « Station de RTK Community », ici seulement : `edition_name` de
# /api/system, titre du rapport de diagnostic et sa ligne « Logiciel : ». Vérifié (Rust : ancien nom
# exact, jamais le nouveau ; C : nouveau exact, jamais l'ancien ; autant de fois), puis le Rust est
# récrit avec le texte du C et tout le reste est comparé tel quel. Le code d'édition (`edition`) n'est
# pas touché (décision D2).
NOM_RUST, NOM_C = 'Station de RTK Community', 'RTKC Station'
PHRASES = [(f.format(NOM_RUST), f.format(NOM_C)) for f in ('{} — rapport de diagnostic\n', 'Logiciel : {}\n')]


def nom_servi(nom, r, c, cmp=None):
    cmp = cmp or comparer
    if isinstance(r, tuple) and isinstance(c, tuple) and len(r) == len(c) == 2 and isinstance(r[1], dict) \
            and isinstance(c[1], dict) and 'edition_name' in r[1]:
        cmp(f'{nom} : nom servi (edition_name : Rust ancien, C nouveau)', (NOM_RUST, NOM_C),
            (r[1]['edition_name'], c[1].get('edition_name')))
        return (r[0], {**r[1], 'edition_name': c[1].get('edition_name')})
    if isinstance(r, str) and isinstance(c, str):
        for vieux, neuf in PHRASES:
            n = r.count(vieux)
            if n:
                cmp(f'{nom} : nom servi « {neuf.strip()} » (Rust ancien, C nouveau, autant de fois)', (n, 0, n, 0),
                    (n, r.count(neuf), c.count(neuf), c.count(vieux)))
                r = r.replace(vieux, neuf)
    return r


# Noms des fichiers téléchargés (décision du propriétaire du 17/12/2026, « tout renommer ») : le
# programme unique écrit « rtkc-… » là où le Rust écrit « rtkc-… » (journaux, rapport). Vérifié
# exactement (même en-tête, seul le nom change), puis ramené au Rust.
FICHIERS = (('filename="diagnostic-rtkc-', 'filename="diagnostic-rtkc-'), ('filename="rtkc-', 'filename="rtkc-'))


def fichier_servi(nom, er, ec, cmp=None):
    cmp = cmp or comparer
    vr, vc = er.get('content-disposition'), ec.get('content-disposition')
    if not vr:
        return ec
    for vieux, neuf in FICHIERS:
        if any(vieux in v for v in vr):
            attendu = [v.replace(vieux, neuf) for v in vr]
            cmp(f'{nom} : nom du fichier servi « {neuf[10:]}… » (Rust ancien, C nouveau)', attendu, vc)
            return {**ec, 'content-disposition': vr} if vc == attendu else ec
    return ec


def essai_fichier_servi():
    """L'outil de l'écart : vrai couple ramené ; contre-épreuves en écart (C à l'ancien nom, C sans en-tête,
    C qui change autre chose)."""
    er = {'content-disposition': ['attachment; filename="rtkc-kernel.log"'], 'cache-control': ['no-store']}
    ed = {'content-disposition': ['attachment; filename="diagnostic-rtkc-<d>.txt"']}

    def essai(r, c):
        vus = []
        x = fichier_servi('essai', r, c, lambda _n, a, b: vus.append(a != b))
        return any(vus) or x != r
    # Dans le dépôt de travail l'ancien nom (« rtkc- ») et le nouveau (« rtkc- ») diffèrent : un C qui
    # garde l'ancien nom doit se voir (écart). Dans l'export de la Station, la table de marque a déjà
    # remplacé l'ancien par le nouveau, y compris dans le Rust de référence : les deux sont identiques et
    # aucun écart n'existe plus à voir. Les paires de FICHIERS sont donc toutes différentes, ou toutes
    # identiques (contrôlé), et le contre-essai « C à l'ancien nom » attend un écart exactement quand
    # elles diffèrent.
    differ = {v != n for v, n in FICHIERS}
    comparer('essai fichier_servi : les deux noms de fichier sont tous différents ou tous identiques', True, len(differ) == 1)
    comparer('essai fichier_servi : vrai couple (journal, rapport) ; ancien nom, sans en-tête, autre chose',
             (False, False, differ == {True}, True, True),
             (essai(er, {**er, 'content-disposition': ['attachment; filename="rtkc-kernel.log"']}),
              essai(ed, {'content-disposition': ['attachment; filename="diagnostic-rtkc-<d>.txt"']}),
              essai(er, er), essai(er, {'cache-control': ['no-store']}),
              essai(er, {**er, 'content-disposition': ['attachment; filename="rtkc-service.log"']})))


def essai_nom_servi():
    """L'outil de l'écart : vrai couple ramené à l'égalité ; contre-épreuves en écart (C avec l'ancien
    nom, C sans la ligne « Logiciel », C qui change autre chose, edition_name de l'ancien nom)."""
    r = 'Station de RTK Community — rapport de diagnostic\nx\nLogiciel : Station de RTK Community\nVersion : 0.1.0\n'
    c = r.replace(NOM_RUST, NOM_C)

    def essai(a, b):
        vus = []
        return any(vus) if nom_servi('essai', a, b, lambda _n, x, y: vus.append(x != y)) == b else True
    sr, sc = ('json', {'edition': 'station', 'edition_name': NOM_RUST}), ('json', {'edition': 'station', 'edition_name': NOM_C})
    comparer('essai nom_servi (diag) : vrai couple ; ancien nom, ligne absente, autre chose ; système vrai, système ancien',
             (False, True, True, True, False, True),
             (essai(r, c), essai(r, r), essai(r, c.replace('Logiciel : RTKC Station\n', '')), essai(r, c.replace('x', 'y')),
              essai(sr, sc), essai(sr, sr)))


def texte_rapport(b):
    t = b.decode('utf-8', 'replace')
    t = re.sub(r'\d{4}-\d\d-\d\d \d\d:\d\d UTC', '<heure>', t)
    t = re.sub(r'\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(\.\d+)?Z', '<date>', t)
    t = re.sub(r'sd-banc-\d+/[^/" ]+', '<dossier>', t)
    t = re.sub(r'"(at_ms|since_ms|started_ms|last_seen_ms|free_bytes|used_pct|total_bytes|uptime_s)": ?[0-9.]+',
               r'"\1":<n>', t)
    for r, x in MESURES:
        t = r.sub(x, t)
    return t


# Chaînes suspendues (le moteur des entrées n'est pas porté : côté C, leurs états resteraient ceux
# du départ) ; une sortie NTRIP vers le caster du banc et une vers un port fermé.
CONFIG_DIAG = '''[station]
name = "Banc diag"

[api]
listen = "127.0.0.1:{port}"

[[pipeline]]
id = "serie"
enabled = false

[[pipeline.input]]
kind = "serial"
device = "/dev/ttyBANC0"
baud = 115200

[[pipeline.output]]
kind = "ntrip"
host = "127.0.0.1"
port = {caster}
mountpoint = "BANC"
name = "banc"
password_env = "BANC_CASTER_MDP"

[[pipeline.output]]
kind = "ntrip"
host = "127.0.0.1"
port = {mort}
mountpoint = "FERME"
password_env = "BANC_CASTER_MDP"

[[pipeline.output]]
kind = "rinex"
dir = "archives"

[[pipeline]]
id = "tcp"
enabled = false

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{mort}"

[[pipeline.output]]
kind = "file"
dir = "/tmp/essai-0/sd-banc-fichiers"
'''


def scenario_diag():
    env = {'RUST_LOG': 'warn'}
    p, procs, dirs = paire('diag', env=env, masque=masque_diag, config=CONFIG_DIAG)
    try:
        time.sleep(3.0)
        p.appel('/api/diagnostics', 'GET', '/api/diagnostics', longueur=False)
        p.appel('/api/diagnostics HEAD', 'HEAD', '/api/diagnostics', longueur=False)
        p.appel('/api/diagnostics POST', 'POST', '/api/diagnostics', b'{}',
                {'Origin': 'http://127.0.0.1:{port}', 'Content-Type': 'application/json'})
        for q in ['', '?source=station', '?source=service', '?source=kernel', '?source=kernel&all=1',
                  '?source=kernel&all=1&level=warn&n=12', '?source=service&q=Millip%C3%A8de&n=5',
                  '?source=autre&level=error', '?source=kernel&q=usb&n=+20', '?source=station&level=debug&q=%00x',
                  '?source=kernel&n=abc&all=2', '?source=service&source=kernel', '?n=99999999999999999999']:
            p.appel(f'/api/diagnostics/logs{q}', 'GET', '/api/diagnostics/logs' + q)
            p.appel(f'/api/diagnostics/logs.txt{q}', 'GET', '/api/diagnostics/logs.txt' + q, longueur=False)
        # rapport : en-tête de date et mesures masqués
        sr, hr, br = requete(p.pr, 'GET', '/api/diagnostics/report.txt')
        sc, hc, bc = requete(p.pc, 'GET', '/api/diagnostics/report.txt')
        comparer('report.txt : statut', sr, sc)
        m = lambda h: {k: [re.sub(r'\d{8}-\d{4}', '<d>', x) for x in v] for k, v in h.items() if k != 'content-length'}
        JUGE.ecart('nom du fichier servi', lambda r, c, cmp: (r, fichier_servi('report.txt', r, c, cmp)),
                   'report.txt : en-têtes', m(hr), m(hc), comparer)
        tc = rapport_sans_machine(masquer_port(texte_rapport(bc), p.pc))
        JUGE.ecart('nom servi', lambda r, c, cmp: (nom_servi('report.txt', r, c, cmp), c), 'report.txt : texte',
                   rapport_sans_machine(masquer_port(texte_rapport(br), p.pr)), tc, comparer)
    finally:
        for x in procs:
            arreter(x)
    vu = []
    for d in dirs:
        try:
            with open(os.path.join(d, 'diag-demarrages.json')) as f:
                b = masque_diag('', json.load(f))
            if GEL and isinstance(b, list):
                # identifiant du démarrage de la machine du banc (banc figé)
                JUGE.declarer('valeur propre à la machine', 'diagnostic de la machine')
                b = [dict(x, id='<machine>') if isinstance(x, dict) and 'id' in x else x for x in b]
            vu.append(b)
        except (FileNotFoundError, ValueError) as e:
            vu.append(repr(e))
    comparer('diag-demarrages.json', vu[0], vu[1])


SCENARIOS = {'pilier': scenario_pilier, 'pilier-flux': scenario_pilier_flux, 'system': scenario_system, 'stockage': scenario_stockage,
             'sauvegarde': scenario_sauvegarde, 'agents': scenario_agents, 'diag': scenario_diag}



def essai_port_entier():
    """Le port d'essai n'est remplacé que s'il est un nombre entier à lui seul : jamais un morceau
    d'un nombre plus long (port 44073 tiré dans la CI de #315, au milieu de 18446744073709551615 dans
    la réponse « sortie … inconnue » de la Station C : faux écart)."""
    comparer('forme : port 44073 dans 18446744073709551615', ('octets', b'sortie 18446744073709551615 inconnue, 127.0.0.1:<port>'),
             Paire.forme(None, '/x', b'sortie 18446744073709551615 inconnue, 127.0.0.1:44073', 44073))
    comparer('texte du rapport : port 44073 dans 18446744073709551615', 'sortie 18446744073709551615 inconnue, 127.0.0.1:<port>', masquer_port('sortie 18446744073709551615 inconnue, 127.0.0.1:44073', 44073))


def main():
    essai_port_entier()
    with JUGE.auto_essai('nom_servi'):
        essai_nom_servi()
    with JUGE.auto_essai('fichier_servi'):
        essai_fichier_servi()
    essai_port_libre()
    shutil.rmtree(RACINE, ignore_errors=True)
    os.makedirs(RACINE)
    seuls = [s for s in os.environ.get('BANC_SEULS', '').split(',') if s]
    for nom, f in SCENARIOS.items():
        if seuls and nom not in seuls:
            continue
        f()
    COMPTE['ecarts'] += JUGE.fin(COMPTE['ecarts'])
    print(f"banc point 6 : {COMPTE['comparaisons']} comparaisons, {COMPTE['ecarts']} écarts")
    if COMPTE['ecarts'] == 0:
        shutil.rmtree(RACINE, ignore_errors=True)
    sys.exit(1 if COMPTE['ecarts'] else 0)


def charger_gel():
    """Juge du banc figé (c_port/tools/banc_gel.py) : sans BANC_GEL, rien ne change."""
    if 'banc_gel' not in sys.modules:
        s = importlib.util.spec_from_file_location(
            'banc_gel', os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../tools/banc_gel.py'))
        m = importlib.util.module_from_spec(s)
        sys.modules['banc_gel'] = m
        s.loader.exec_module(m)
    return sys.modules['banc_gel']


JUGE = charger_gel().juge('diag', globals())
JUGE.noter('PORT_CASTER', CASTER_PORT)
main()

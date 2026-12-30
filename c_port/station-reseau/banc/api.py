"""Banc de l'API de la Station (lot A, tranche 2) : lance l'exécutable Rust (rtkc-station)
et l'exécutable C sur 127.0.0.1, chacun dans son dossier (même station.toml, mêmes fichiers),
envoie les mêmes requêtes dans le même ordre et compare statut, en-têtes utiles et corps ; puis
compare les fichiers écrits. Seules les valeurs tirées au hasard ou datées sont masquées (jeton
du cookie, identifiant et dates de session, empreinte et sel du mot de passe, horodatage du
journal) ; leur forme est vérifiée.

Usage : python3 -I banc/api.py <rtkc-station Rust> <rtkc-station C> [préfixe C…]"""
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
import gzip
import difflib
import datetime

# Racine de la Station Rust de référence : ST_RUST_RACINE (posé par le Makefile, ST16RUST), sinon
# celle du hub, trois dossiers au-dessus de ce banc.
RUST_RACINE = os.environ.get('ST_RUST_RACINE') or os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../..')
RINEX = os.path.join(RUST_RACINE, 'crates/gnss-engine/tests/data/tlsg-galileo-extrait.rnx')

RUST, CBIN = sys.argv[1], sys.argv[2]

# Programme unique : la Station C sert l'interface Rust avec les remplacements documentés de
# station-reseau/ui_unique.py (réglages pro selon le mode, « mode pro » au lieu de « Master ») ; le
# banc applique les mêmes à ce que sert le Rust, puis compare au bit près.
_spec = importlib.util.spec_from_file_location(
    'ui_unique', os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'ui_unique.py'))
ui_unique = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ui_unique)
PREFIXE = sys.argv[3:]
LENT = 10.0 if PREFIXE else 1.0  # valgrind : le C répond une vingtaine de fois plus lentement
RACINE = f'/tmp/essai-0/sr-banc-{os.getpid():07d}'
# Début du banc : les dates écrites par les stations pendant le banc tombent après lui.
DEBUT_BANC = time.time()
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
name = "Banc"
tagline = "  Banc de la tranche 2  "

[api]
listen = "127.0.0.1:{port}"

[snmp]
listen = "127.0.0.1:{snmp}"
community_file = "secrets/snmp"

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
kind = "ntrip"
host = "127.0.0.1"
port = 9
mountpoint = "BANC"
password_file = "secrets/caster"

[[pipeline.output]]
kind = "tcp_server"
listen = "127.0.0.1:{port2}"

[[pipeline.output]]
kind = "rinex"
dir = "rinex"

[[pipeline.output]]
kind = "file"
dir = "rtcm"

[[pipeline]]
id = "serie"
enabled = false

[[pipeline.input]]
kind = "serial"
device = "/dev/ttyACM9"

[[pipeline]]
id = "secours"
enabled = false

[[pipeline.input]]
kind = "file"
path = "/dev/null"
'''

JOURNAL = [
    {"id": "hub-1", "at_utc": "2026-11-20T10:00:00+00:00", "subject": "hub", "from": None, "level": "good",
     "title": "Liaison au hub établie", "reason": "r", "cause": "c", "todo": "t", "link": None},
    {"id": "securite-2", "at_utc": "2026-11-20T11:00:00+00:00", "subject": "securite", "from": None, "level": "warn",
     "title": "Essai é", "reason": "x" * 30, "cause": "c", "todo": "t", "link": "https://exemple"},
]


def port_udp_libre():
    """Port UDP libre, jamais rendu deux fois (voir port_libre)."""
    while True:
        u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        u.bind(('127.0.0.1', 0))
        p = u.getsockname()[1]
        u.close()
        if p not in PORTS_RENDUS:
            PORTS_RENDUS.add(p)
            return p


# Date des fichiers préparés, prise une fois (seconde entière, du jour : rien n'est « ancien »).
DATE_PREPARATION = int(time.time())


# Valeur inventée pour le banc : ce n'est le mot de passe de rien.
TEXTE_FICTIF_CASTER = 'motdepasse-du-caster'
PREUVE = [{'kind': 'caster', 'host': '127.0.0.1', 'mountpoint': 'BANC', 'typeable': True}]
MDP_CHOISI = set()


def preparer(nom, port, port2, lecture_protegee, snmp=0):
    d = os.path.join(RACINE, nom)
    os.makedirs(os.path.join(d, 'secrets'), mode=0o700)
    cfg = CONFIG.format(port=port, port2=port2, snmp=snmp)
    with open(os.path.join(d, 'secrets/snmp'), 'w') as f:
        f.write('communaute-du-banc\n')
    os.chmod(os.path.join(d, 'secrets/snmp'), 0o600)
    if lecture_protegee:
        cfg = cfg.replace('[api]\n', '[api]\nuser = "admin"\n')
    with open(os.path.join(d, 'station.toml'), 'w') as f:
        f.write(cfg)
    with open(os.path.join(d, 'station.toml.avant-reglage-20261101-100000'), 'w') as f:
        f.write(cfg.replace('name = "Banc"', 'name = "Ancien nom"').replace('[[pipeline]]\nid = "secours"', '# copie\n[[pipeline]]\nid = "secours"'))
    with open(os.path.join(d, 'secrets/caster'), 'w') as f:
        f.write(TEXTE_FICTIF_CASTER + '\n')
    os.chmod(os.path.join(d, 'secrets/caster'), 0o600)
    with open(os.path.join(d, 'journal-etats.jsonl'), 'w') as f:
        for e in JOURNAL:
            f.write(json.dumps(e, ensure_ascii=False, separators=(',', ':')) + '\n')
    # Enregistrements (sorties rinex, indice 2, et file, indice 3).
    with open(RINEX, 'rb') as f:
        obs = f.read()
    jour = os.path.join(d, 'rinex/20261026')
    os.makedirs(jour)
    os.makedirs(os.path.join(d, 'rinex/20261025'))
    os.makedirs(os.path.join(d, 'rtcm/20261120'))
    with open(os.path.join(jour, 'TLSG00FRA_R_20262990000_01H_30S_MO.rnx'), 'wb') as f:
        f.write(obs)
    with open(os.path.join(jour, 'TLSG00FRA_R_20262990100_01H_30S_MO.rnx.gz'), 'wb') as f:
        f.write(gzip.compress(obs, mtime=0))
    with open(os.path.join(jour, 'CASSE_MO.rnx'), 'wb') as f:
        f.write('     3.04           OBSERVATION DATA    M   é\n'.encode())
    with open(os.path.join(jour, 'TRONQUE_MO.rnx'), 'wb') as f:
        f.write(obs[:700])
    with open(os.path.join(d, 'rinex/20261025/x.tmp'), 'wb') as f:
        f.write(b'1')
    with open(os.path.join(d, 'rtcm/20261120/BANC_20261120_10.rtcm3'), 'wb') as f:
        f.write(bytes(range(256)) * 40)
    with open(os.path.join(d, 'corrections.jsonl'), 'w') as f:
        f.write('{"at_utc":"2026-11-01T00:00:00Z","pipeline":"base","delta_enu_m":[0.01,0,0]}\npas du json\n')
        for k in range(12):
            f.write(json.dumps({"k": k, "é": [k, None, 1.5]}) + '\n')
    with open(os.path.join(d, 'advice.jsonl'), 'w') as f:
        f.write('{"finding":"glonass_bias_missing","pipeline":"base"}\n\n[1,2]\n')
    # Même date de modification pour les fichiers préparés des deux places : la place du Rust et celle
    # du C sont préparées l'une après l'autre, et un passage de seconde entre les deux donnait des
    # `modified_utc` différents (copies des réglages, enregistrements) sans que rien ne diffère.
    for racine, _, noms in os.walk(d):
        for n in noms:
            os.utime(os.path.join(racine, n), (DATE_PREPARATION, DATE_PREPARATION))
    return d


def materiel_sans_ttys():
    """Un seul arbre fictif partagé par les deux places du banc, sans lien avec le matériel."""
    d = f'{RACINE}/materiel'
    for nom in ('sys/class/tty', 'dev/serial/by-id', 'dev/serial/by-path'):
        os.makedirs(f'{d}/{nom}', exist_ok=True)
    return d


def lancer(binaire, dossier, port, prefixe):
    env = dict(os.environ)
    env['STATION_CONFIG'] = os.path.join(dossier, 'station.toml')
    env['RUST_LOG'] = 'warn'
    # Les visiteurs du banc, sur 127.0.0.1, tiennent lieu d'appareils du réseau local.
    env['STATION_LOCAL_NETWORKS'] = '127.0.0.0/8'
    materiel = materiel_sans_ttys()
    env.update(STATION_SYS_DIR=materiel + '/sys', STATION_DEV_DIR=materiel + '/dev',
               STATION_SERIAL_BY_ID=materiel + '/dev/serial/by-id', STATION_SERIAL_BY_PATH=materiel + '/dev/serial/by-path')
    env.pop('STATION_ADD_RECEIVER', None)
    env.pop('STATION_ALLOWED_HOSTS', None)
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


def attendre_second_releve(port):
    """Attend que la surveillance de la station ait relevé la machine deux fois (`cpu_pct`, qui
    n'existe qu'à partir du second relevé, présent dans `GET /api/monitor`). La surveillance relève
    la machine au démarrage puis toutes les 10 s ; avant le second relevé, `/api/monitor` n'a pas
    de `cpu_pct` et la table SNMP a une ligne de moins. Sans cette attente, la forme de ces réponses
    disait seulement si la question tombait avant ou après le second relevé (Station sous valgrind,
    une vingtaine de fois plus lente : après ; sans lanceur : avant). Après lui, elle ne change
    plus : les questions sont posées à un instant fixé par rapport aux relevés. Lecture seule, non
    comparée ; seulement quand la lecture n'est pas protégée."""
    fin = time.time() + 120 * LENT
    while time.time() < fin:
        st, _, b = requete(port, 'GET', '/api/monitor')
        if st == 200:
            try:
                h = json.loads(b).get('host') or {}
            except ValueError:
                h = {}
            if h.get('cpu_pct') is not None:
                return
        time.sleep(0.5)
    raise SystemExit(f'station sur {port} : pas de second relevé de la machine après {120 * LENT:.0f} s')


def requete(port, methode, chemin, corps=None, entetes=None):
    c = http.client.HTTPConnection('127.0.0.1', port, timeout=30)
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


JETON = re.compile(r'rtkc_session=[A-Za-z0-9_-]{43};')


def masquer_entetes(hs):
    out = {}
    for k, vs in hs.items():
        vv = []
        for v in vs:
            if k == 'set-cookie':
                v2 = JETON.sub('rtkc_session=<jeton>;', v)
                vv.append(v2)
            else:
                vv.append(v)
        out[k] = vv
    return out


VOLATILS = {'id', 'created_utc', 'last_seen_utc'}


def masquer_json(v, cle=None):
    if isinstance(v, dict):
        return {k: (('<' + k + '>' if isinstance(x, str) else x) if k in VOLATILS and cle == 'sessions'
                    else masquer_json(x, k)) for k, x in v.items()}
    if isinstance(v, list):
        out = [masquer_json(x, cle) for x in v]
        if cle == 'sessions':
            # ordre « vu le plus récemment d'abord » : à la seconde près, il dépend de l'horloge
            out.sort(key=lambda x: json.dumps(x, sort_keys=True))
        return out
    return v


def journal(v):
    """Entrées du journal écrites pendant le banc : identifiant et date masqués ; horloge et
    mesures de la machine (now_ms, uptime_s, mémoire disponible, charge) de l'état."""
    if isinstance(v, dict) and 'now_ms' in v and 'uptime_s' in v:
        v['now_ms'] = '<ms>'
        v['uptime_s'] = '<s>' if isinstance(v['uptime_s'], int) and 0 <= v['uptime_s'] < 600 else v['uptime_s']
        m = v.get('capacity', {}).get('machine') if isinstance(v.get('capacity'), dict) else None
        if isinstance(m, dict):
            for k in ('mem_available_mb', 'load1'):
                if k in m:
                    m[k] = '<mesure>'
    if isinstance(v, dict) and isinstance(v.get('entries'), list):
        for e in v['entries']:
            if isinstance(e, dict) and e.get('subject') in ('securite', 'ssr') and e.get('id') != 'securite-2':
                e['id'] = e['subject'] + '-<ms>'
                e['at_utc'] = '<date>'
    # état du mode base SSR : date d'écriture
    if isinstance(v, dict) and set(v) == {'at_utc', 'in_service'}:
        v['at_utc'] = '<date>'
    if isinstance(v, dict) and isinstance(v.get('ssr_state'), dict) and 'at_utc' in v['ssr_state']:
        v['ssr_state']['at_utc'] = '<date>'
    return v


HOTE_VOLATIL = {'cpu_pct', 'load', 'cpu_freq_mhz', 'temp_c', 'mem_used_pct', 'swap_used_pct', 'disk_used_pct',
                'uptime_s', 'net', 'station_rss_mb', 'disk_path', 'mem_total_mb', 'disk_total_gb'}


def surveillance(v):
    """`GET /api/monitor` : les mesures de la machine (relevées par chaque processus à son heure)
    sont masquées, leur présence gardée ; chaînes comparées telles quelles ; alertes et
    événements comparés par clé et niveau (leur message porte des mesures)."""
    if not (isinstance(v, dict) and 'history_points' in v):
        return v
    h = v.get('host')
    if isinstance(h, dict):
        for k in HOTE_VOLATIL:
            if k in h:
                h[k] = '<mesure>' if h[k] is not None else None
    v['history_points'] = '<n>'
    v['alerts'] = sorted((a.get('key'), a.get('level')) for a in v.get('alerts', []))
    v['events'] = sorted((e.get('event'), e.get('key'), e.get('level')) for e in v.get('events', []))
    return v


def historique(v):
    """`GET /api/monitor/history` : pas, colonnes et chaînes ; valeurs masquées."""
    if not (isinstance(v, dict) and 'load1' in v and 'pipelines' in v):
        return v
    return {'step_s': v['step_s'], 'cles': sorted(v),
            'chaines': [(c.get('id'), sorted(c), [o.get('label') for o in c.get('outputs', [])]) for c in v['pipelines']]}


ATTENTE = re.compile(rb'r\xc3\xa9essayez dans [0-9]+ s')


def masquer_ports(v, ports, cle=''):
    """Ports tirés au hasard et dossiers d'essai masqués valeur par valeur, jamais dans le texte JSON :
    remplacé dans le texte, un port au milieu d'un nombre (port 28445 dans 1796892844596) rendait le
    corps illisible, comparé alors octet par octet, et le banc échouait au hasard des ports tirés.
    Textes et clés : chaque occurrence est remplacée. Entiers : seulement dans un champ de port
    (« port », « …_port ») ; un compteur, une taille ou une date égale par hasard à un port reste comparé."""
    def texte(s):
        for p in ports:
            # port entier seulement, jamais un morceau d'un nombre plus long (garde des chiffres des deux côtés)
            s = re.sub(r'(?<![0-9])(?<![0-9]\.)' + str(p) + r'(?![0-9])(?!\.[0-9])', '<port>', s)
        return s
    if isinstance(v, dict):
        return {texte(k): masquer_ports(x, ports, k) for k, x in v.items()}
    if isinstance(v, list):
        return [masquer_ports(x, ports, cle) for x in v]
    if isinstance(v, str):
        return texte(v)
    if (isinstance(v, int) and not isinstance(v, bool) and (cle == 'port' or cle.endswith('_port'))
            and str(v) in {str(p) for p in ports}):
        return '<port>'
    return v


def forme_json(b, ports=()):
    try:
        json.loads(b)
    except (ValueError, UnicodeDecodeError):
        # corps non JSON (fichier servi) : comparé tel quel, sans masquer les ports (un numéro de
        # port peut apparaître dans les données)
        return ('octets', b)
    # durée restante d'un verrou : elle dépend de l'heure de la requête
    b = ATTENTE.sub('réessayez dans <n> s'.encode(), b)
    try:
        return ('json', historique(surveillance(journal(masquer_json(masquer_ports(json.loads(b), ports))))))
    except (ValueError, UnicodeDecodeError):
        return ('octets', b)


def essai_forme_json():
    """Le masquage des ports ne casse pas un nombre qui contient un port, et ne touche un entier
    égal à un port que dans un champ de port."""
    corps = (b'{"since_ms":1796892844596,"port":28445,"listen_port":28445,"sent":28445,'
             b'"h":"127.0.0.1:28445","d":"/tmp/r0/x","127.0.0.1:28445":[28445]}')
    comparer('forme_json : port d\'essai au milieu d\'un nombre',
             ('json', {'since_ms': 1796892844596, 'port': '<port>', 'listen_port': '<port>', 'sent': 28445,
                       'h': '127.0.0.1:<port>', 'd': '<port>/x', '127.0.0.1:<port>': [28445]}),
             forme_json(corps, ('/tmp/r0', 28445)))


def charger_gel():
    """Juge du banc figé (c_port/tools/banc_gel.py) : sans BANC_GEL, rien ne change."""
    if 'banc_gel' not in sys.modules:
        s = importlib.util.spec_from_file_location(
            'banc_gel', os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../tools/banc_gel.py'))
        m = importlib.util.module_from_spec(s)
        sys.modules['banc_gel'] = m
        s.loader.exec_module(m)
    return sys.modules['banc_gel']


def _lignes(v):
    """Valeur d'un fichier comparé (fichiers()) en lignes lisibles pour un diff : octets décodés,
    sinon une ligne par élément (journal) ou la représentation."""
    if isinstance(v, (bytes, bytearray)):
        return bytes(v).decode('utf-8', 'backslashreplace').splitlines()
    if isinstance(v, tuple):
        return [l for x in v for l in _lignes(x)]
    if isinstance(v, list):
        return [repr(x) for x in v]
    return [repr(v)]


def detail_fichiers(a, b):
    """Écart entre deux relevés de fichiers (dictionnaire nom -> valeur) : fichiers présents d'un
    seul côté, puis diff unifié complet de chaque fichier différent (affichage seulement : la
    comparaison reste exacte)."""
    for k in sorted(set(a) | set(b)):
        if k not in b:
            print(f'  fichier {k} : présent chez le Rust seulement')
        elif k not in a:
            print(f'  fichier {k} : présent chez le C seulement')
        elif a[k] != b[k]:
            print(f'  fichier {k} : diff unifié (--- Rust, +++ C)')
            for l in difflib.unified_diff(_lignes(a[k]), _lignes(b[k]), f'Rust/{k}', f'C/{k}', lineterm=''):
                print(f'    {l}')


def comparer(nom, a, b):
    COMPTE['comparaisons'] += 1
    if a != b:
        COMPTE['ecarts'] += 1
        print(f'ÉCART {nom}\n  Rust : {str(a)[:600]}\n  C    : {str(b)[:600]}')
        if isinstance(a, dict) and isinstance(b, dict) and nom.startswith('fichiers'):
            detail_fichiers(a, b)
        if isinstance(a, tuple) and isinstance(b, tuple) and a[0] == b[0] == 'octets':
            k = next((i for i in range(min(len(a[1]), len(b[1]))) if a[1][i] != b[1][i]), None)
            print(f'  longueurs {len(a[1])} / {len(b[1])}, premier octet différent : {k}')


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


def refus_sans_session(nom, quoi, r, c, cmp):
    """Refus de la Station C contrôlé pour lui-même, puis rendu aux deux places."""
    if quoi == 'statut':
        cmp(f'{nom} : refus (C)', 401, c)
        cmp(f'{nom} : refusé aussi par le Rust', True, r in (401, 422))
    elif quoi == 'en-têtes':
        cmp(f'{nom} : refus jamais gardé en cache (C)', ['no-store'], c.get('cache-control'))
    else:
        cmp(f'{nom} : motif du refus (C)', 'login_required', c[1].get('code') if c[0] == 'json' else c)
    return c, c


COMMANDE_MACHINE = (', ou sur la machine : sudo rtkc-station --reset-password '
                    '(avec Docker : docker exec, puis docker restart)')


def creation_locale(nom, quoi, r, c, cmp):
    """Même refus que le Rust ; la Station C ajoute la commande de la machine, contrôlée ici."""
    if quoi == 'en-têtes':
        r, c = dict(r), dict(c)
        longueurs = [int(e.pop('content-length')[0]) for e in (r, c)]
        cmp(f'{nom} : longueur, commande ajoutée', len(COMMANDE_MACHINE), longueurs[1] - longueurs[0])
        return r, c
    texte = c[1].get('error', '') if c[0] == 'json' else ''
    cmp(f'{nom} : commande de la machine donnée', True, texte.endswith(COMMANDE_MACHINE))
    return r, (c[0], dict(c[1], error=texte.removesuffix(COMMANDE_MACHINE))) if c[0] == 'json' else c


def acces_local(nom, ui, brut, entetes, ancien, relais):
    """Vérifier les nouvelles clés de la Station C avant de comparer tout le reste au Rust.
    Le chemin de la liste des ports est celui du banc et jamais celui de la machine."""
    v = json.loads(brut)
    if ui in ('/api/login', '/api/login/setup', '/api/status'):
        libre = not relais and not v.get('read_protected', False)
        comparer(f'{nom} : accès local', v.pop('local_access', None), libre)
        comparer(f'{nom} : session réelle', v.pop('has_session', None), ancien['logged_in'])
        if ui == '/api/status':
            comparer(f'{nom} : rappel sans mot de passe', v.pop('password_missing', None),
                     True if libre and not MDP_CHOISI else None)
        else:
            # Premier mot de passe : la liste dit quel secret retaper, jamais sa valeur.
            if v['configured']:
                MDP_CHOISI.add(nom)
            comparer(f'{nom} : secret à retaper', v.pop('setup_proof', None), PREUVE if v['setup_allowed'] else None)
        if ui in ('/api/login', '/api/login/setup'):
            comparer(f'{nom} : règles de connexion', (v.pop('local_password', None), v.pop('remote_blocked', None)),
                     (v['read_protected'], relais and not v['configured']))
        comparer(f'{nom} : accès sans session sauf lecture protégée', v.get('logged_in'), libre or ancien['logged_in'])
        v['logged_in'] = ancien['logged_in']
    elif ui in ('/api/devices', '/api/settings'):
        dev = v if ui == '/api/devices' else v['devices']
        comparer(f'{nom} : ports fictifs', dev['by_id_dir'], materiel_sans_ttys() + '/dev/serial/by-id')
        if JUGE.rejeu:
            # La référence a été produite avant l'isolation sous le répertoire du banc.
            dev['by_id_dir'] = '/dev/serial/by-id'
    if ui == '/api/status' and not JUGE.actif:
        # taskset : vérification distincte des deux mesures si l'affinité est restreinte.
        # La Station Rust compte les processeurs accessibles, le C ceux de la machine.
        accessibles, en_ligne = len(os.sched_getaffinity(0)), os.sysconf('SC_NPROCESSORS_ONLN')
        if accessibles != en_ligne:
            machine = v['capacity']['machine']
            comparer(f'{nom} : processeurs accessibles et en ligne', (accessibles, en_ligne),
                     (ancien['capacity']['machine']['cores'], machine['cores']))
            machine['cores'] = accessibles
    if ui == '/api/settings':
        # Les trois chaînes du banc sont suspendues. Aucun message MSM n'a été reçu.
        comparer(f'{nom} : identifiant MSM absent sur les chaînes suspendues',
                 [(p['id'], p.pop('msm_station_id', 'absent')) for p in v['pipelines']],
                 [('base', None), ('serie', None), ('secours', None)])
        comparer(f'{nom} : clé publique absente', v['station'].pop('update_signing_key', 'absente'), None)
    corps = json.dumps(v, ensure_ascii=False, separators=(',', ':')).encode()
    if 'content-length' in entetes:
        comparer(f'{nom} : longueur du corps C', entetes['content-length'], [str(len(brut))])
        entetes['content-length'] = [str(len(corps))]
    return corps


class Paire:
    def __init__(self, pr, pc, ports_r=(), ports_c=(), jeton_r=None, jeton_c=None):
        self.pr, self.pc = pr, pc
        self.ports_r, self.ports_c = ports_r, ports_c
        self.jr, self.jc = jeton_r, jeton_c

    def appel(self, nom, methode, chemin, corps=None, entetes=None, cookie=False, garder=False):
        hr = dict(entetes or {})
        hc = dict(entetes or {})
        if cookie and self.jr:
            hr['Cookie'] = f'a=b; rtkc_session={self.jr}'
            hc['Cookie'] = f'a=b; rtkc_session={self.jc}'
        for h in (hr, hc):
            for k in list(h):
                if isinstance(h[k], str) and '{port}' in h[k]:
                    h[k] = h[k].replace('{port}', str(self.pr if h is hr else self.pc))
        # Accès non authentifié historique : hors du réseau local. Le pendant local, sans
        # cookie, est vérifié par vigie_c, mots_de_passe.py, restauration.py et limites.py.
        relais = (not cookie and chemin in ('/api/position', '/api/logout', '/api/records/delete',
                                             '/api/settings/ssr-state', '/api/notify/test')) or nom in ('basic faux', 'login après logout')
        if relais:
            hr['Forwarded'] = hc['Forwarded'] = 'for=127.0.0.1'
        # Le cas HTTPS annonce un relais par X-Forwarded-Proto seul. Ne pas ajouter Forwarded
        # dans ce cas, afin de vérifier ce seul en-tête et le cookie sécurisé sur la même réponse.
        relais = relais or 'X-Forwarded-Proto' in hc
        sr, er, br = requete(self.pr, methode, chemin, corps, hr)
        bibli = False
        if os.environ.get('BANC_VERBEUX'):
            print(f'{sr} {nom}')
        sc, ec, bc = requete(self.pc, methode, chemin, corps, hc)
        ui = chemin.split('?')[0]
        # écarts voulus jugés au rejeu figé contre le relevé du Rust (tools/banc_gel.py, ecart) : par
        # point (statut, en-têtes, corps), l'outil qui rend le couple à comparer
        outils = {}
        if JUGE.rejeu and (methode, chemin) in VIGIE_C:
            outils = racine_vigie_rejeu(nom, methode, chemin, (sr, er, br), (sc, ec, bc))
        elif not JUGE.geler:
            # au gel, la Station Rust tient aussi la place C : l'écart n'a rien à vérifier (il l'est au
            # rejeu, contre les points statut, en-têtes et corps du relevé du Rust)
            sc, ec, bc = racine_vigie(nom, methode, chemin, (sr, er, br), (sc, ec, bc))
        if sr == 200 and methode == 'GET' and ui.startswith('/ui/') and ui[4:] in ui_unique.REMPLACEMENTS and \
                JUGE.rust_place_r:
            br = ui_unique.unifier(ui[4:], br)
            if 'content-length' in er:
                er['content-length'] = [str(len(br))]
        if sr == sc == 200 and methode == 'GET' and ui == '/ui/bibliotheques.json':
            # Écart voulu (sortie du Rust, étape 1, 16/12/2026) : le Rust liste ses crates (Cargo.lock),
            # la Station C les bibliothèques C qu'elle lie (station-reseau/bibliotheques-c.tsv, relue
            # contre l'exécutable par make test-station-c). Statut et en-têtes comparés ; le corps C est
            # vérifié pour lui-même : liste de [nom, version, licence], licence toujours donnée.
            try:
                v = json.loads(bc)
                bon = isinstance(v, list) and bool(v) and all(
                    isinstance(e, list) and len(e) == 3 and all(isinstance(x, str) for x in e) and e[0] and e[2]
                    for e in v)
            except ValueError:
                bon = False
            comparer(f'{nom} : liste des bibliothèques C (nom, version, licence)', True, bon)
            br = bc
            bibli = True
            for e in (er, ec):
                e.pop('content-length', None)
        if sr == sc == 200 and methode == 'GET' and ui == '/api/status':
            # nom servi (edition_name) : vérifié et ramené sur le corps lu (forme_json), longueur non
            # comparée (/api/status, plus bas)
            outils['corps'] = ('nom servi', lambda r, c, cmp: nom_servi(nom, r, c, cmp))
        if methode == 'POST' and 'sans session' in nom and ui != '/api/logout':
            # La Station C refuse avant de lire le corps, réponse jamais gardée en cache ; le Rust lit d'abord.
            outils.update({q: ('refus sans session', lambda r, c, cmp, q=q: refus_sans_session(nom, q, r, c, cmp))
                           for q in ('statut', 'en-têtes', 'corps')})
        if nom == 'setup relayé':
            outils.update({q: ('création locale', lambda r, c, cmp, q=q: creation_locale(nom, q, r, c, cmp))
                           for q in ('en-têtes', 'corps')})
        if sr == sc == 200 and methode == 'GET' and ui == '/api/records/check':
            fichier, brut = chemin.rsplit('/', 1)[-1], bc
            outils['corps'] = ('contrôle RINEX', lambda r, c, cmp: controle_rinex(nom, fichier, r, c, cmp))
            outils['en-têtes'] = ('contrôle RINEX', lambda r, c, cmp: longueur_controle(nom, brut, r, c, cmp))
        if sr == sc == 200 and ui == '/api/position/parse' and CONSEIL_REPERE.encode() in bc:
            lu = bc
            outils['corps'] = ('conseil de repère', lambda r, c, cmp: conseil_repere(nom, r, c, cmp))
            outils['en-têtes'] = ('conseil de repère', lambda r, c, cmp: longueur_controle(nom, lu, r, c, cmp))
        if not JUGE.geler and sr == sc == 200 and ui in ('/api/login', '/api/login/setup', '/api/status', '/api/settings', '/api/devices'):
            reference = JUGE.reference(f'{nom} : corps') if JUGE.rejeu else forme_json(br, self.ports_r)
            with JUGE.controles('accès local'):
                ancien = reference[1] if reference else {}
                bc = acces_local(nom, ui, bc, ec, ancien, relais)
                if not JUGE.rust_place_r:
                    br = acces_local(nom, ui, br, er, ancien, relais)
        if sr == sc == 200 and methode == 'GET' and ui == '/api/settings':
            rust = JUGE.valeur(f'{nom} : réglages du Rust', br)
            bc2 = mode_automatique(nom, rust, bc, self.ports_c[0] if self.ports_c else None)
            if not JUGE.rust_place_r:
                # banc figé, rejeu : la place Rust tient le C ; même ajustement qu'à la place C
                with JUGE.sans_jugement():
                    br2 = mode_automatique(nom, rust, br, self.ports_r[0] if self.ports_r else None)
                br = br2
            if bc2 is not bc:
                bc = bc2
                for e in (er, ec):
                    e.pop('content-length', None)
        def point(quoi, a, b):
            if quoi in outils:
                JUGE.ecart(outils[quoi][0], outils[quoi][1], f'{nom} : {quoi}', a, b, comparer)
            else:
                comparer(f'{nom} : {quoi}', a, b)
        point('statut', sr, sc)
        if chemin.split('?')[0] in ('/api/monitor', '/api/monitor/history', '/api/status', '/api/journal/etats',
                                 '/api/settings/ssr-state') or \
                ATTENTE.search(br) or ATTENTE.search(bc):
            # corps aux valeurs masquées (mesures, horloge ; to_rfc3339 écrit 0, 3, 6 ou 9 décimales
            # selon l'instant) : sa longueur n'est pas comparée
            for e in (er, ec):
                e.pop('content-length', None)
        point('en-têtes', masquer_entetes(er), masquer_entetes(ec))
        if bibli:
            with JUGE.direct('corps de /ui/bibliotheques.json'):  # corps du C aux deux places
                comparer(f'{nom} : corps', forme_json(br, self.ports_r), forme_json(bc, self.ports_c))
        else:
            point('corps', forme_json(br, self.ports_r), forme_json(bc, self.ports_c))
        if garder:
            for e, attr in ((er, 'jr'), (ec, 'jc')):
                for v in e.get('set-cookie', []):
                    m = re.search(r'rtkc_session=([^;]*);', v)
                    if m:
                        setattr(self, attr, m.group(1) or None)
        return sr, br


def recepteurs(dossier):
    """Récepteurs de station.toml comptés comme le programme unique (entrées de toutes les
    chaînes, sauf les secours `chain`)."""
    import tomllib
    with open(os.path.join(dossier, 'station.toml'), 'rb') as f:
        cfg = tomllib.load(f)
    return sum(1 for p in cfg.get('pipeline', []) for i in p.get('input', [])
               if i.get('kind') != 'chain' and i.get('role', 'receiver') == 'receiver')


def mode_ecrit(dossier):
    """Clé `mode` de station.toml telle que l'interrupteur la montre (« auto » si absente)."""
    import tomllib
    with open(os.path.join(dossier, 'station.toml'), 'rb') as f:
        return tomllib.load(f).get('mode', 'auto')


# Programme unique (17/12/2026, recette de la Station) : la racine et /pairing mènent aux pages Vigie,
# le Rust sert encore l'ancienne page. Seul endroit où cet écart est admis : la réponse du Rust est
# vérifiée (ancienne page HTML, ancienne adresse), celle du C exactement (redirection, sans corps),
# puis la réponse du C est ramenée à celle du Rust ; tout autre écart reste un écart.
VIGIE_C = {
    ('GET', '/'): (302, {'location': ['/vigie/accueil.html'], 'cache-control': ['no-store'], 'content-length': ['0']}, b''),
    ('HEAD', '/'): (302, {'location': ['/vigie/accueil.html'], 'cache-control': ['no-store'], 'content-length': ['0']}, b''),
    ('GET', '/pairing'): (308, {'location': ['/vigie/reglages-appairage.html'], 'content-length': ['0']}, b''),
    ('HEAD', '/pairing'): (308, {'location': ['/vigie/reglages-appairage.html'], 'content-length': ['0']}, b''),
}


def ancienne_page_rust(methode, chemin, r):
    """Vrai si le Rust répond bien par son ancienne page (/) ou sa redirection d'origine (/pairing)."""
    sr, er, br = r
    if chemin == '/':
        return sr == 200 and er.get('content-type') == ['text/html; charset=utf-8'] and \
            (b'<html' in br.lower() if methode == 'GET' else br == b'')
    return sr == 308 and er.get('location') == ['/#reglages/station']


def racine_vigie(nom, methode, chemin, r, c, cmp=None):
    """Écart voulu de la racine et de /pairing (VIGIE_C) : vérifié, puis la réponse du C ramenée à celle
    du Rust. Rend la réponse du C à comparer."""
    cmp = cmp or comparer
    att = VIGIE_C.get((methode, chemin))
    if att is None:
        return c
    bon = ancienne_page_rust(methode, chemin, r)
    cmp(f'{nom} : écart voulu (Rust : ancienne page ; C : page Vigie, exactement)', (True, att), (bon, c))
    return r if bon and c == att else c


def racine_vigie_rejeu(nom, methode, chemin, a, c):
    """Au rejeu figé (C aux deux places) : la réponse du Rust est celle que la référence garde pour
    les points statut, en-têtes et corps ; l'écart est vérifié comme en Rust contre C (racine_vigie :
    Rust, ancienne page ; C, page Vigie exactement), aux deux places du C, contrôles jugés en direct.
    Rend les outils des trois points (tools/banc_gel.py, ecart) : vérifié, le C est ramené au relevé
    du Rust ; sinon il reste tel quel (écart)."""
    corps = JUGE.reference(f'{nom} : corps')
    r = (JUGE.reference(f'{nom} : statut'), JUGE.reference(f'{nom} : en-têtes'),
         corps[1] if isinstance(corps, tuple) and len(corps) == 2 else corps)
    bon = []
    with JUGE.controles('page Vigie à la racine'):
        for place, x in (('place Rust', a), ('place C', c)):
            bon.append(racine_vigie(f'{nom} ({place})', methode, chemin, r, x) is r)

    def outil(rv, cv, _cmp):
        return (rv, rv) if all(bon) else (rv, cv)
    return {q: ('page Vigie à la racine', outil) for q in ('statut', 'en-têtes', 'corps')}


def essai_racine_vigie():
    """L'outil de l'écart : vrai couple ramené à l'égalité ; contre-épreuves en écart (C qui sert encore
    l'ancienne page, C qui mène ailleurs, C sans cache-control, Rust qui ne sert plus l'ancienne page)."""
    page = (200, {'content-type': ['text/html; charset=utf-8'], 'cache-control': ['no-store']}, b'<!doctype html><html>')
    app = (308, {'location': ['/#reglages/station'], 'content-length': ['0']}, b'')

    def essai(m, ch, r, c):
        vus = []
        x = racine_vigie('essai', m, ch, r, c, lambda _n, a, b: vus.append(a != b))
        return any(vus) or x != r
    autre = (302, {'location': ['/vigie/reglages.html'], 'cache-control': ['no-store'], 'content-length': ['0']}, b'')
    sans = (302, {'location': ['/vigie/accueil.html'], 'content-length': ['0']}, b'')
    with JUGE.auto_essai('racine_vigie'):
        comparer('essai racine_vigie : vrai couple (/, /pairing) ; ancienne page, ailleurs, sans cache-control, Rust changé',
                 (False, False, True, True, True, True),
                 (essai('GET', '/', page, VIGIE_C[('GET', '/')]), essai('GET', '/pairing', app, VIGIE_C[('GET', '/pairing')]),
                  essai('GET', '/', page, page), essai('GET', '/', page, autre), essai('GET', '/', page, sans),
                  essai('GET', '/pairing', VIGIE_C[('GET', '/pairing')], VIGIE_C[('GET', '/pairing')])))


NOM_RUST, NOM_C = 'Station de RTK Community', 'RTKC Station'


def nom_servi(nom, fr, fc, cmp=None):
    """Écart voulu du programme unique (règle du nom servi, 17/12/2026) : le nom affiché
    (`edition_name` de /api/status) est « RTKC Station », là où le Rust de l'édition Station dit
    « Station de RTK Community ». fr, fc : corps lus (forme_json). Vérifié ici (le Rust donne exactement
    l'ancien nom, le C exactement le nouveau), puis le C est ramené au Rust pour comparer le reste au
    bit près ; rend (fr, fc'). Le code d'édition (`edition`) n'est pas touché (décision D2)."""
    cmp = cmp or comparer
    if not (isinstance(fr, tuple) and isinstance(fc, tuple) and fr[:1] == fc[:1] == ('json',) and
            isinstance(fr[1], dict) and isinstance(fc[1], dict) and 'edition_name' in fr[1] and 'edition_name' in fc[1]):
        return fr, fc
    cmp(f'{nom} : nom servi (edition_name)', (NOM_RUST, NOM_C), (fr[1]['edition_name'], fc[1]['edition_name']))
    return fr, ('json', {**fc[1], 'edition_name': fr[1]['edition_name']})


def essai_nom_servi():
    """L'outil de l'écart du nom servi : vrai couple ramené à l'égalité ; contre-épreuves en écart (C
    avec l'ancien nom, C qui change autre chose) ; un corps sans edition_name n'est pas touché."""
    r = ('json', {'edition': 'station', 'edition_name': NOM_RUST, 'x': 1})

    def essai(c):
        vus = []
        a, b = nom_servi('essai', r, c, lambda _n, x, y: vus.append(x != y))
        return any(vus) or a != b
    with JUGE.auto_essai('nom_servi'):
        comparer('essai nom_servi : vrai couple ; ancien nom, autre chose ; sans edition_name', (False, True, True, False),
                 (essai(('json', {**r[1], 'edition_name': NOM_C})), essai(r), essai(('json', {**r[1], 'edition_name': NOM_C, 'x': 2})),
                  nom_servi('essai', ('json', {'a': 1}), ('json', {'a': 2}), lambda *_: None) != (('json', {'a': 1}), ('json', {'a': 2}))))


# Avertissement que le C ajoute au contrôle de l'extrait RINEX du banc (quatre époques de 0 h) : attendu
# mot pour mot, selon l'heure du nom donné au fichier.
CONTROLE_RINEX_C = {
    'TLSG00FRA_R_20262990000_01H_30S_MO.rnx':
        'période annoncée par le nom incomplète : 0 époque(s) absente(s) au début, 116 à la fin',
    'TLSG00FRA_R_20262990100_01H_30S_MO.rnx.gz':
        'époques en dehors de la période annoncée par le nom du fichier',
}


def controle_rinex(nom, fichier, fr, fc, cmp=None):
    """Écart voulu du contrôle RINEX (/api/records/check) : le C y ajoute ce que le Rust ne voit pas
    (période du nom incomplète, fichier coupé ; station/st_rinex_controle.h). Pour un fichier du banc, le
    dernier constat du C doit être exactement l'avertissement de CONTROLE_RINEX_C ; il est retiré, avec
    son unité dans `warnings`, et le reste du rapport est comparé tel quel. fr, fc : corps lus
    (forme_json) ; rend (fr, fc')."""
    cmp = cmp or comparer
    if not (isinstance(fr, tuple) and isinstance(fc, tuple) and fr[:1] == fc[:1] == ('json',) and
            isinstance(fr[1], dict) and isinstance(fc[1], dict) and fc[1].get('findings') and fichier in CONTROLE_RINEX_C):
        return fr, fc
    attendu = {'level': 'warning', 'line': 0, 'message': CONTROLE_RINEX_C[fichier]}
    cmp(f'{nom} : constat propre au C', (False, attendu), (attendu in fr[1].get('findings', []), fc[1]['findings'][-1]))
    return fr, ('json', {**fc[1], 'findings': fc[1]['findings'][:-1], 'warnings': fc[1]['warnings'] - 1})


def longueur_controle(nom, bc, er, ec, cmp=None):
    """En-têtes du même point : content-length du C vérifié contre son corps, puis ramené au Rust."""
    cmp = cmp or comparer
    if 'content-length' not in er:
        return er, ec
    cmp(f'{nom} : content-length du C', [str(len(bc))], ec.get('content-length'))
    return er, {**ec, 'content-length': er['content-length']}


# Conseil d'un rapport de position : le calcul en ligne de l'IGN, fermé le 28/12/2026, n'est plus cité en C.
CONSEIL_REPERE = 'faites calculer la position dans ce repère'
CONSEIL_IGN = CONSEIL_REPERE + ' (IGN « Calcul GNSS en ligne »)'


def conseil_repere(nom, fr, fc, cmp=None):
    """Écart voulu de /api/position/parse : chaque conseil du Rust qui cite l'IGN est, en C, le même texte sans
    cette parenthèse, et aucun autre ne change. Vérifié, puis le texte du Rust est remis dans le corps du C."""
    cmp = cmp or comparer
    if not (isinstance(fr, tuple) and isinstance(fc, tuple) and fr[:1] == fc[:1] == ('json',) and
            isinstance(fr[1], dict) and isinstance(fc[1], dict) and any(CONSEIL_IGN in w for w in fr[1].get('warnings') or [])):
        return fr, fc
    cmp(f'{nom} : conseils du C, sans le calcul en ligne de l\'IGN',
        [w.replace(CONSEIL_IGN, CONSEIL_REPERE) for w in fr[1]['warnings']], fc[1].get('warnings'))
    return fr, ('json', {**fc[1], 'warnings': fr[1]['warnings']})


def essai_conseil_repere():
    """L'outil : vrai couple ramené à l'égalité ; contre-épreuves en écart (IGN encore cité, autre conseil, autre champ)."""
    r = {'frame': 'ITRF2020', 'warnings': [f'a : {CONSEIL_IGN}, sinon b', 'x']}

    def essai(**plus):
        vus = []
        c = {'frame': 'ITRF2020', 'warnings': [f'a : {CONSEIL_REPERE}, sinon b', 'x'], **plus}
        a, b = conseil_repere('essai', ('json', r), ('json', c), lambda _n, p, q: vus.append(p != q))
        return any(vus) or a != b
    with JUGE.auto_essai('conseil_repere'):
        comparer('essai conseil_repere : vrai couple ; IGN cité, autre conseil, autre champ', (False, True, True, True),
                 (essai(), essai(warnings=r['warnings']), essai(warnings=[f'a : {CONSEIL_REPERE}, sinon b', 'y']), essai(frame='RGF93')))


def essai_controle_rinex():
    """L'outil de l'écart du contrôle RINEX : vrai couple ramené à l'égalité ; contre-épreuves en écart
    (constat absent, autre texte, autre champ changé, longueur fausse)."""
    f = 'TLSG00FRA_R_20262990000_01H_30S_MO.rnx'
    bon = {'level': 'warning', 'line': 0, 'message': CONTROLE_RINEX_C[f]}
    x = {'level': 'warning', 'line': 0, 'message': 'x'}
    r = {'gaps': 0, 'warnings': 1, 'findings': [x]}

    def essai(c):
        vus = []
        a, b = controle_rinex('essai', f, ('json', r), ('json', c), lambda _n, p, q: vus.append(p != q))
        return any(vus) or a != b

    def longueur(n):
        vus = []
        a, b = longueur_controle('essai', b'abc', {'content-length': ['2']}, {'content-length': [n]},
                                 lambda _n, p, q: vus.append(p != q))
        return any(vus) or a != b
    with JUGE.auto_essai('controle_rinex'):
        comparer('essai controle_rinex : vrai couple ; constat absent, autre texte, autre champ ; longueur juste, fausse',
                 (False, True, True, True, False, True),
                 (essai({'gaps': 0, 'warnings': 2, 'findings': [x, bon]}), essai(r),
                  essai({'gaps': 0, 'warnings': 2, 'findings': [x, x]}),
                  essai({'gaps': 1, 'warnings': 2, 'findings': [x, bon]}), longueur('3'), longueur('2')))


def mode_automatique(nom, br, bc, dossier):
    """Écart voulu du 16/12/2026 (docs/migration-c/ecarts-station-tout-pro.md) : plus de mode
    simple/pro, tout est pro d'origine ; un récepteur branché n'est plus ajouté tout seul. Le Rust
    (oracle) de l'édition Station reste en « simple », limité à 3 casters, avec ajout automatique.
    Chaque différence est vérifiée ici (valeurs attendues du C), puis ramenée à celle du Rust pour
    comparer tout le reste sans rien affaiblir. Le nom de la fonction est gardé pour l'appelant."""
    try:
        r, c = json.loads(br), json.loads(bc)
    except ValueError:
        return bc
    if not (isinstance(r, dict) and isinstance(c, dict) and 'mode' in c and 'mode' in r):
        return bc
    comparer(f'{nom} : plus de carte du mode (mode_setting absent du C)', 'mode_setting' in c, False)
    if r.get('edition') == c.get('edition') == 'station' and r.get('mode') == 'simple':
        comparer(f'{nom} : tout pro d\'origine (mode, max_outputs, auto_receivers)',
                 (c.get('mode'), c.get('max_outputs'), c.get('auto_receivers')), ('pro', None, False))
        c['mode'], c['max_outputs'], c['auto_receivers'] = r['mode'], r.get('max_outputs'), r.get('auto_receivers')
    elif r.get('edition') == c.get('edition') == 'master':
        comparer(f'{nom} : Master : tout pro, ajout manuel (auto_receivers)', (c.get('mode'), c.get('auto_receivers')),
                 ('pro', False))
        c['auto_receivers'] = r.get('auto_receivers')
    return json.dumps(c, ensure_ascii=False, separators=(',', ':')).encode()


DATE_RFC3339 = re.compile(r'[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.([0-9]{3}|[0-9]{6}|[0-9]{9}))?\+00:00')


def date_ecrite(x):
    """Date écrite par une station pendant le banc (to_rfc3339 de chrono, st_rfc3339 du C) : sa
    valeur dépend de l'instant, sa forme est vérifiée en entier. UTC « +00:00 », 0, 3, 6 ou 9
    décimales, la forme la plus courte qui garde la valeur (jamais de groupe final « 000 »), et un
    instant pris entre le début du banc et maintenant. Le nombre de décimales dépend de l'instant :
    sur une machine virtuelle Hyper-V (exécuteurs GitHub), l'horloge avance par pas de 100 ns, et une
    date sur dix tombe sur une microseconde ronde (6 décimales au lieu de 9) ; comparer la longueur
    des dates des deux stations donnait un faux écart (CI de la PR #8, 22/12/2026)."""
    if not isinstance(x, str):
        return ('date', 'pas une chaîne', x)
    m = DATE_RFC3339.fullmatch(x)
    if not m:
        return ('date', 'forme', x)
    dec = m.group(1) or ''
    if dec and dec[-3:] == '000':
        return ('date', 'décimales non réduites', x)
    try:
        t = datetime.datetime.fromisoformat(x[:19] + '+00:00').timestamp() + (int(dec) / 10 ** len(dec) if dec else 0.0)
    except ValueError:
        return ('date', 'illisible', x)
    if not DEBUT_BANC - 1.0 <= t <= time.time() + 1.0:
        return ('date', 'hors du banc', x)
    return ('date', 'bonne')


def essai_date_ecrite():
    """date_ecrite accepte les quatre formes de to_rfc3339 prises pendant le banc et refuse le reste
    (décimales non réduites, 4 décimales, « Z », autre fuseau, date d'avant le banc ou à venir)."""
    t = datetime.datetime.fromtimestamp(int(DEBUT_BANC), datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%S')
    cas = [t + '.123456789+00:00', t + '.123456+00:00', t + '.123+00:00', t + '+00:00', t + '.123456000+00:00',
           t + '.000+00:00', t + '.1234+00:00', t + 'Z', t + '.123456789+01:00', '2026-11-01T00:00:00+00:00',
           '2099-01-01T00:00:00+00:00', 35]
    comparer('date_ecrite : formes acceptées et refusées',
             ['bonne'] * 4 + ['décimales non réduites'] * 2 + ['forme'] * 3 + ['hors du banc'] * 2 + ['pas une chaîne'],
             [date_ecrite(x)[1] for x in cas])


def fichiers(d):
    out = {}
    for base, _, noms in os.walk(d):
        for n in noms:
            p = os.path.join(base, n)
            rel = os.path.relpath(p, d)
            if rel.endswith('.log') or rel.startswith('etat-programme') or rel.startswith('fluxhist') \
                    or rel.startswith('diag') or rel.startswith('agents') or rel.startswith('etats-'):
                continue
            if rel == '.station.toml.derniere-bonne':  # propre au C, après une minute de marche (st_secours.h, test-mode-secours)
                continue
            if rel == 'enregistrements-disques.json':  # propre au C : disque de chaque dossier d'enregistrement (st_place.h)
                continue
            with open(p, 'rb') as f:
                b = f.read()
            mode = oct(os.stat(p).st_mode & 0o777)
            if rel == 'secrets/ui-password':
                ok = re.fullmatch(rb'pbkdf2-sha256\$100000\$[A-Za-z0-9+/]{22}==\$[A-Za-z0-9+/]{43}=\n', b) is not None
                out[rel] = (mode, 'forme', ok)
            elif rel == 'secrets/sessions.json':
                v = json.loads(b)
                v['fingerprint'] = len(v['fingerprint'])
                v['sessions'] = [{k: (len(x) if k in ('id', 'token_sha256') else
                                      date_ecrite(x) if k in ('created_utc', 'last_seen_utc') else x)
                                  for k, x in s.items()} for s in v['sessions']]
                out[rel] = (mode, v, b.endswith(b'\n'))
            elif rel == 'ssr-etat.json':
                v = json.loads(b)
                v['at_utc'] = date_ecrite(v['at_utc'])
                out[rel] = (mode, v)
            elif rel.startswith('station.toml'):
                # configuration et ses copies : ports propres à chaque exécutable remplacés
                out[rel] = (mode, re.sub(rb'127\.0\.0\.1:[0-9]+', b'127.0.0.1:<port>', b))
            elif rel == 'journal-etats.jsonl':
                lignes = []
                for l in b.decode().splitlines():
                    e = json.loads(l)
                    if e.get('subject') in ('securite', 'ssr') and e['id'] != 'securite-2':
                        e['id'] = e['subject'] + '-<ms>'
                        e['at_utc'] = '<date>'
                    lignes.append(e)
                out[rel] = (mode, lignes)
            else:
                out[rel] = (mode, b)
    return out


def scenario(p):
    # Pages et scripts.
    p.appel('page', 'GET', '/')
    p.appel('page HEAD', 'HEAD', '/')
    for n in ['common.js', 'i18n-en.js', 'settings.js', 'hubx.js', 'monitor.js', 'agents.js', 'tabs.js',
              'receiver.js', 'system.js', 'diag.js', 'records.js', 'flux.js', 'webui.js', 'position.js', 'antennes-igs.js',
              'bibliotheques.json', 'charte.css', 'inconnu.js', 'common%2Ejs', 'common.js%00', '%C3%A9',
              'station.html', 'setup.html', '..%2Fapi']:
        p.appel(f'/ui/{n}', 'GET', '/ui/' + n)
    p.appel('/ui/ POST', 'POST', '/ui/common.js', b'', {'Origin': 'http://127.0.0.1:{port}'})
    # Routes inconnues, méthodes, redirection.
    for c in ['/api/inconnue', '/api/config/', '/API/config', '/ui', '/ui/', '/ui/a/b', '//', '/api/login?x=1']:
        p.appel(f'GET {c}', 'GET', c)
    for m, c in [('DELETE', '/api/login'), ('PUT', '/api/config'), ('GET', '/api/logout'), ('OPTIONS', '/'),
                 ('PATCH', '/api/login/setup'), ('GET', '/api/position/parse'), ('PUT', '/api/setup/survey'),
                 ('POST', '/api/config')]:
        p.appel(f'{m} {c}', m, c, b'' if m != 'GET' else None, {'Origin': 'http://127.0.0.1:{port}'})
    p.appel('/pairing', 'GET', '/pairing')
    # Garde : Host et Origin.
    p.appel('host refusé', 'GET', '/api/config', None, {'Host': 'attaquant.example'})
    p.appel('host local', 'GET', '/api/config', None, {'Host': 'station.local:8080'})
    p.appel('host ip', 'GET', '/api/config', None, {'Host': '127.0.0.54'})
    p.appel('origin absente', 'POST', '/api/login', b'{}', {'Content-Type': 'application/json'})
    p.appel('origin autre site', 'POST', '/api/login', b'{}',
            {'Content-Type': 'application/json', 'Origin': 'https://attaquant.example'})
    p.appel('sec-fetch-site', 'POST', '/api/logout', b'', {'Sec-Fetch-Site': 'same-origin'})
    # Configuration et journal.
    p.appel('config', 'GET', '/api/config')
    p.appel('health', 'GET', '/health')
    p.appel('health HEAD', 'HEAD', '/health')
    p.appel('status', 'GET', '/api/status')
    p.appel('position', 'GET', '/api/position')
    p.appel('surveillance', 'GET', '/api/monitor')
    p.appel('périphériques', 'GET', '/api/devices')
    p.appel('réglages', 'GET', '/api/settings')
    p.appel('échanges hub', 'GET', '/api/hub/exchanges')
    p.appel('échanges hub n', 'GET', '/api/hub/exchanges?n=5000')
    p.appel('pilier', 'GET', '/api/pilier')
    for q in ['', '?pipeline=base', '?pipeline=inconnue', '?pipeline=secours']:
        p.appel(f'ssr-check {q}', 'GET', '/api/settings/ssr-check' + q)
    for q in ['', '?name=station.toml.avant-x', '?name=../x', '?name=station.toml.avant-reglage-20261101-100000']:
        p.appel(f'copy-diff {q}', 'GET', '/api/settings/copy-diff' + q)
    for q in ['', '?minutes=5', '?minutes=0&points=1', '?points=99999&minutes=99999', '?minutes=x', '?minutes=2&minutes=3',
              '?minutes=%31%30', '?points=+20', '?minutes=-1']:
        p.appel(f'historique {q}', 'GET', '/api/monitor/history' + q)
    p.appel('journal', 'GET', '/api/journal/etats')
    # Connexion : création du mot de passe, sessions, déconnexion.
    o = {'Origin': 'http://127.0.0.1:{port}', 'Content-Type': 'application/json'}
    p.appel('login état', 'GET', '/api/login')
    p.appel('login sans mot de passe', 'POST', '/api/login', b'{"password":"x"}', o)
    p.appel('login sans content-type', 'POST', '/api/login/setup', b'{"password":"x"}',
            {'Origin': 'http://127.0.0.1:{port}'})
    p.appel('setup relayé', 'POST', '/api/login/setup', b'{"password":"motdepasse-long"}',
            dict(o, **{'X-Forwarded-For': '1.2.3.4'}))
    p.appel('setup court', 'POST', '/api/login/setup', b'{"password":"court"}', o)
    p.appel('setup sans champ', 'POST', '/api/login/setup', b'{"autre":1}', o)
    # Corps refusés par l'extracteur Json<T> (messages de serde_json, ligne et colonne).
    for b in [b'', b' ', b'{', b'{"password":', b'{"password":1}', b'{"password":"x",}', b'[]', b'["court"]',
              b'{"password":"x"} x', b'{"password":"\\q"}', b'{"password":"a\nb"}', b'{"password":"\xff"}',
              b'{"password":null}', b'{"password":"x","password":"y"}', b'\n\n{"x":[1,2,}', b'tru',
              b'{"password":"\\ud83d"}', b'{"password":1.5e300}', b'{"password":-0}', b'"x"', b'{"a"1}',
              b'{1:2}', b'{"x":{"y":[[[{"z":-1e-7}]]]},"password":"ok"}']:
        p.appel(f'setup corps {b!r}', 'POST', '/api/login/setup', b, o)
        p.appel(f'position corps {b!r}', 'POST', '/api/position/parse', b, o)
    p.appel('content-type +json', 'POST', '/api/position/parse', b'{"text":"x"}',
            dict(o, **{'Content-Type': 'application/vnd.station+json; charset=utf-8'}))
    p.appel('content-type texte', 'POST', '/api/position/parse', b'{"text":"x"}',
            dict(o, **{'Content-Type': 'text/json'}))
    p.appel('en-tête invalide', 'POST', '/api/login/setup', b'{"password":"motdepasse-long"}',
            dict(o, **{'User-Agent': 'banc\x01/1.0'}))
    p.appel('setup', 'POST', '/api/login/setup', b'{"password":"motdepasse-long","proof":"%s","x":[1]}'.replace(b'%s', TEXTE_FICTIF_CASTER.encode()),
            dict(o, **{'User-Agent': 'banc/1.0 (é\xa0)'.encode('latin-1').decode('latin-1')}), garder=True)
    p.appel('setup encore', 'POST', '/api/login/setup', b'{"password":"motdepasse-long"}', o)
    p.appel('login état connecté', 'GET', '/api/login', cookie=True)
    p.appel('config connecté', 'GET', '/api/config', cookie=True)
    p.appel('status connecté', 'GET', '/api/status', cookie=True)
    p.appel('position connecté', 'GET', '/api/position', cookie=True)
    p.appel('login refusé', 'POST', '/api/login', b'{"password":"faux-mot-de-passe"}', o)
    p.appel('login', 'POST', '/api/login', b'{"password":"motdepasse-long"}',
            dict(o, **{'User-Agent': 'second appareil'}))
    p.appel('login https', 'POST', '/api/login', b'{"password":"motdepasse-long"}',
            dict(o, **{'X-Forwarded-Proto': ' HTTPS '}))
    p.appel('basic', 'GET', '/api/login', None, {'Authorization': 'Basic dTptb3RkZXBhc3NlLWxvbmc='})
    p.appel('basic faux', 'GET', '/api/login', None, {'Authorization': 'Basic dTpmYXV4'})
    p.appel('logout distant sans session', 'POST', '/api/logout', b'{"id":"abc"}', o)
    p.appel('logout illisible', 'POST', '/api/logout', b'{"all":"oui"}', o)
    p.appel('logout', 'POST', '/api/logout', b'', o, cookie=True, garder=True)
    p.appel('login après logout', 'GET', '/api/login', cookie=True)
    p.appel('login de nouveau', 'POST', '/api/login', b'{"password":"motdepasse-long"}', o, garder=True)
    p.appel('logout tous', 'POST', '/api/logout', b'{"all":true}', o, cookie=True)
    # Rapport de position collé.
    rapport = ('Coordonnées ITRF2020\nX: 4201000.512 m\nY: 177000.204 m\nZ: 4779000.733 m\n').encode()
    p.appel('position', 'POST', '/api/position/parse', json.dumps({'text': rapport.decode()}).encode(), o)
    p.appel('position vide', 'POST', '/api/position/parse', b'{"text":""}', o)
    p.appel('position texte', 'POST', '/api/position/parse', b'{"text":"rien d\'utile ici"}', o)
    p.appel('journal après', 'GET', '/api/journal/etats')
    enregistrements(p, o)


def enregistrements(p, o):
    p.appel('records', 'GET', '/api/records')
    j = '20261026/'
    for q in ['pipeline=base&index=3&path=20261120/BANC_20261120_10.rtcm3',
              'pipeline=base&index=2&path=' + j + 'TLSG00FRA_R_20262990000_01H_30S_MO.rnx',
              'pipeline=base&index=2&path=' + j + 'TLSG00FRA_R_20262990100_01H_30S_MO.rnx.gz',
              'pipeline=base&index=2&path=BANC', 'pipeline=base&index=2&path=' + j + 'absent.rnx',
              'pipeline=base&index=1&path=' + j + 'CASSE_MO.rnx', 'pipeline=autre&index=2&path=' + j + 'CASSE_MO.rnx',
              'pipeline=base&index=x&path=' + j + 'CASSE_MO.rnx', 'pipeline=base&index=2&path=../rinex/x',
              'pipeline=base&index=2&path=20261025/x.tmp', 'pipeline=base&index=2&path=20261026%2FCASSE_MO.rnx',
              'pipeline=base&index=2&path=' + j]:
        p.appel(f'records/file {q}', 'GET', '/api/records/file?' + q)
        p.appel(f'records/check {q}', 'GET', '/api/records/check?' + q)
    p.appel('records/file HEAD', 'HEAD', '/api/records/file?pipeline=base&index=3&path=20261120/BANC_20261120_10.rtcm3')
    for b in [b'{"pipeline":"base","index":2,"path":"20261026/CASSE_MO.rnx"}', b'{"pipeline":"base","index":2}',
              b'{"pipeline":"base","index":-1,"path":"x/y"}']:
        p.appel(f'records/delete sans session {b}', 'POST', '/api/records/delete', b, o)
    p.appel('login pour supprimer', 'POST', '/api/login', b'{"password":"motdepasse-long"}', o, garder=True)
    for b in [b'{"pipeline":"base","index":2,"path":"20261026/CASSE_MO.rnx"}',
              b'{"pipeline":"base","index":2,"path":"20261026/CASSE_MO.rnx"}',
              b'{"pipeline":"base","index":2,"path":"20261025"}',
              b'{"pipeline":"base","index":7,"path":"20261025/x.tmp"}']:
        p.appel(f'records/delete {b}', 'POST', '/api/records/delete', b, o, cookie=True)
    p.appel('records après', 'GET', '/api/records')
    for b in [b'{"in_service":true}', b'{"in_service":false,"level":"warn","title":"T","reason":"r","cause":"c","todo":"t"}',
              b'{"in_service":true,"inconnu":1}', b'{"level":"good"}', b'{"in_service":true,"level":"autre"}']:
        p.appel(f'ssr-state {b!r}', 'POST', '/api/settings/ssr-state', b, o, cookie=True)
    p.appel('ssr-state sans session', 'POST', '/api/settings/ssr-state', b'{"in_service":true}', o)
    p.appel('réglages après', 'GET', '/api/settings')
    JUGE.propre_au_c(vigie_c, p, o)
    p.appel('notify/test', 'POST', '/api/notify/test', b'{}', o, cookie=True)
    p.appel('notify/test sans session', 'POST', '/api/notify/test', b'{"action":"x"}', o)
    p.appel('notify/test illisible', 'POST', '/api/notify/test', b'{"action":1}', o, cookie=True)
    for b in [b'{"token":"abc","password":"court"}', b'{"token":"abc","password":"assez-long-pour-passer"}',
              b'{"password":"assez-long"}', b'{"token":"","password":"\\u00e9\\u00e9\\u00e9\\u00e9\\u00e9\\u00e9\\u00e9"}']:
        p.appel(f'reset {b!r}', 'POST', '/api/login/reset', b, o)
    for k in range(8):
        p.appel(f'oubli {k}', 'POST', '/api/login/forgot', b'', o)
    p.appel('logout final', 'POST', '/api/logout', b'{"all":true}', o, cookie=True)
    for k in range(6):
        p.appel(f'rafale {k}', 'POST', '/api/login', b'{"password":"rafale"}', o)
    p.appel('login verrouillé', 'POST', '/api/login', b'{"password":"motdepasse-long"}', o)
    p.appel('journal final', 'GET', '/api/journal/etats')


def vigie_c(p, o):
    """Routes propres à la Station C (données Vigie, st_vigie.h) : le Rust ne les a pas (404), le C
    répond ; aucune n'écrit pendant le banc (réglage refusé ou sans connexion), les fichiers et le
    journal comparés ensuite restent ceux du Rust."""
    def entetes(port, cookie, jeton):
        h = {k: v.replace('{port}', str(port)) for k, v in o.items()}
        if cookie and jeton:
            h['Cookie'] = f'rtkc_session={jeton}'
        elif not cookie:
            h['Forwarded'] = 'for=127.0.0.1'
        return h
    for chemin, cles in [('/api/pilier/history', {'points', 'hours', 'step_s', 'keep_days', 'enabled', 'chain'}),
                         ('/api/pilier/history?hours=99999&chain=base', None),
                         ('/api/hub/history', {'points', 'hours', 'step_s', 'keep_days', 'enabled', 'rtt_ms',
                                               'usual_ms'}),
                         ('/api/flux/disponibilite?days=30', {'chains', 'days', 'keep_days', 'enabled'}),
                         ('/api/flux/constellations?chain=base', {'points', 'hours', 'step_s', 'keep_days', 'enabled',
                                                                  'chain', 'elevation_min_deg'}),
                         ('/api/flux/skymap?chain=base&days=30', {'chains', 'hours', 'days', 'keep_days', 'enabled',
                                                                 'az_step_deg', 'el_step_deg'}),
                         ('/api/vigie/settings', {'historiques', 'journal_acces', 'recepteurs_experimentaux', 'code', 'labels',
                                                  'commune', 'pays',
                                                  'duree_jours',
                                                  # groupe « systeme » (suites) : mises à jour, journaux
                                                  'maj_canal', 'maj_auto', 'maj_creneau', 'maj_accord', 'journaux_jours',
                                                  # âge maximal des données des sorties réseau
                                                  'age_max_s',
                                                  # place gardée libre pour les enregistrements
                                                  'enregistrements_max_pct', 'enregistrements_plein',
                                                  # messages du hub déjà lus (avis.js), recherche quotidienne
                                                  # des versions publiées (enligne.js)
                                                  'hub_read', 'update_check_daily'}),
                         ('/api/vigie/reglages', {'pairing', 'technique'}),
                         ('/api/records/push?limit=5', {'outputs', 'tail_bytes'}),
                         ('/api/backup', {'configured', 'running', 'every_h', 'keep', 'local', 'remote', 'journal',
                                          'report'}),
                         ('/api/vigie/24h', {'points', 'hours', 'step_s', 'keep_days', 'enabled', 'chain'}),
                         ('/api/vigie', {'code', 'code_source', 'receivers', 'max_receivers', 'pipelines', 'host',
                                         'installed_ms', 'demarrage', 'detectes', 'receiver_inputs',
                                         'receiver_pending', 'recording_days', 'place'}),
                         ('/api/vigie/hub/relance', {'links'}),
                         # demande de nouvelle moyenne au hub (document 23, propre au C)
                         ('/api/vigie/hub/moyenne', {'links'}),
                         ('/api/vigie/rovers', {'rovers', 'local_casters', 'known'}),
                         ('/api/vigie/references', {'entries'}),
                         # groupe « flux » (pages Flux)
                         ('/api/flux/compteurs', {'chains', 'day_start_ms', 'hours', 'step_s', 'elevation_mask_deg',
                                                  'signal_window_s'}),
                         ('/api/flux/coupures?days=30', {'outages', 'total', 'days', 'keep_days', 'enabled'})]:
        sr, _, _ = requete(p.pr, 'GET', chemin)
        sc, _, bc = requete(p.pc, 'GET', chemin)
        with JUGE.fait_du_rust('routes Vigie absentes du Rust'):
            comparer(f'{chemin} : absente du Rust', sr, 404)
        comparer(f'{chemin} : présente en C', sc, 200)
        v = json.loads(bc)
        if cles:
            comparer(f'{chemin} : clés du C (d\'abord reçues, puis attendues)', sorted(v), sorted(cles))
        if chemin == '/api/vigie':
            comparer('Station déjà réglée : ni liste ni détection', (v['demarrage'], v['detectes']), (None, []))
            # CONFIG contient une seule entrée série suspendue, aucun réglage en attente et
            # aucune journée RINEX en cours. Les fichiers d’archives ne sont pas des journées ouvertes.
            entrees = [{'pipeline': 'serie', 'index': 0, 'data': False, 'observations': False}]
            comparer('Vigie : entrées série', json.dumps(v['receiver_inputs'], sort_keys=True),
                     json.dumps(entrees, sort_keys=True))
            comparer('Vigie : réglages à enregistrer', v['receiver_pending'], [])
            comparer('Vigie : journées en cours', v['recording_days'], [])
            if v['place'] is not None:
                comparer('Vigie : place des enregistrements', set(v['place']),
                         {'etat', 'pct', 'libre', 'reserve', 'a_publier', 'effacer_sous', 'seuil', 'jours_effaces', 'jours_laisses', 'dossier_lien', 'gain', 'disque_absent', 'par_jour', 'jours_restants', 'jours_possibles', 'jours_demandes', 'pause_depuis_ms', 'sorties',
                          'dernier_jour', 'choix', 'prevu'})
        if 'points' in v:
            comparer(f'{chemin} : aucun point pendant le banc (C)', v['points'], [])
            comparer(f'{chemin} : heures bornées (C)', v['hours'], 24 if 'hours' not in chemin else 182 * 24)
    sc, _, bc = requete(p.pc, 'GET', '/api/flux/coupures?days=30')
    comparer('flux/coupures : liste et causes connues (C)', all(x['cause'] in ('reception', 'station') for x in json.loads(bc)['outages']), True)
    sc, _, _ = requete(p.pc, 'GET', '/api/flux/coupures?days=x')
    comparer('flux/coupures : nombre de jours illisible refusé (C)', sc, 400)
    sc, _, _ = requete(p.pc, 'POST', '/api/vigie/settings', b'{"historiques":false}', entetes(p.pc, False, None))
    comparer('vigie/settings sans connexion (C)', sc, 401)
    sc, _, _ = requete(p.pc, 'POST', '/api/vigie/settings', b'{"inconnu":1}', entetes(p.pc, True, p.jc))
    comparer('vigie/settings réglage inconnu refusé (C)', sc, 422)
    sc, _, _ = requete(p.pc, 'POST', '/api/vigie/settings', b'{"code":"a b"}', entetes(p.pc, True, p.jc))
    comparer('vigie/settings code court refusé (C)', sc, 422)
    sr, _, _ = requete(p.pr, 'POST', '/api/outputs/reconnect', b'', entetes(p.pr, False, None))
    with JUGE.fait_du_rust('outputs/reconnect absente du Rust'):
        comparer('outputs/reconnect absente du Rust', sr, 404)
    sc, _, _ = requete(p.pc, 'POST', '/api/outputs/reconnect', b'', entetes(p.pc, False, None))
    comparer('outputs/reconnect sans connexion (C)', sc, 401)
    sc, _, bc = requete(p.pc, 'POST', '/api/outputs/reconnect', b'', entetes(p.pc, True, p.jc))
    comparer('outputs/reconnect : chaînes du banc à l\'arrêt, rien à relancer (C)', (sc, json.loads(bc)),
             (200, {'reconnected': 0}))
    # Enregistrements (page Vigie) : renvoi des périodes RINEX en échec (« Réessayer »).
    sr, _, _ = requete(p.pr, 'POST', '/api/records/push/retry', b'', entetes(p.pr, False, None))
    with JUGE.fait_du_rust('routes Vigie absentes du Rust'):
        comparer('records/push/retry absente du Rust', sr, 404)
    sc, _, _ = requete(p.pc, 'POST', '/api/records/push/retry', b'', entetes(p.pc, False, None))
    comparer('records/push/retry sans connexion (C)', sc, 401)
    sc, _, bc = requete(p.pc, 'POST', '/api/records/push/retry', b'', entetes(p.pc, True, p.jc))
    comparer('records/push/retry : aucune sortie RINEX avec envoi dans le banc (C)', (sc, json.loads(bc)),
             (200, {'retried': 0}))
    sr, _, _ = requete(p.pr, 'POST', '/api/backup/now', b'', entetes(p.pr, False, None))
    with JUGE.fait_du_rust('backup/now absente du Rust'):
        comparer('backup/now absente du Rust', sr, 404)
    sc, _, _ = requete(p.pc, 'POST', '/api/backup/now', b'', entetes(p.pc, False, None))
    comparer('backup/now sans connexion (C)', sc, 401)
    corps = b'{"older_than_days":30,"confirm":false}'
    sr, _, _ = requete(p.pr, 'POST', '/api/records/purge', corps, entetes(p.pr, False, None))
    with JUGE.fait_du_rust('records/purge absente du Rust'):
        comparer('records/purge absente du Rust', sr, 404)
    sc, _, _ = requete(p.pc, 'POST', '/api/records/purge', corps, entetes(p.pc, False, None))
    comparer('records/purge sans connexion (C)', sc, 401)
    sc, _, _ = requete(p.pc, 'POST', '/api/records/purge', corps, entetes(p.pc, True, p.jc))
    comparer('records/purge sans confirmation refusée (C)', sc, 422)
    sc, _, _ = requete(p.pc, 'POST', '/api/records/purge', b'{"older_than_days":0,"confirm":true}',
                       entetes(p.pc, True, p.jc))
    comparer('records/purge 0 jour refusée (C)', sc, 422)
    sr, _, _ = requete(p.pr, 'GET', '/api/vigie/access')
    with JUGE.fait_du_rust('vigie/access absente du Rust'):
        comparer('vigie/access absente du Rust', sr, 404)
    sc, _, _ = requete(p.pc, 'GET', '/api/vigie/access', None, entetes(p.pc, False, None))
    comparer('vigie/access sans connexion (C)', sc, 401)
    sc, _, bc = requete(p.pc, 'GET', '/api/vigie/access', None, entetes(p.pc, True, p.jc))
    comparer('vigie/access désactivé par défaut, vide (C)', (sc, json.loads(bc)['enabled'], json.loads(bc)['entries']),
             (200, False, []))
    # groupe « état » : relance de la liaison au hub (le banc n'a pas de hub), rovers, référence
    sr, _, _ = requete(p.pr, 'POST', '/api/vigie/hub/relancer', b'', entetes(p.pr, False, None))
    with JUGE.fait_du_rust('routes Vigie absentes du Rust'):
        comparer('vigie/hub/relancer absente du Rust', sr, 404)
    sc, _, _ = requete(p.pc, 'POST', '/api/vigie/hub/relancer', b'', entetes(p.pc, False, None))
    comparer('vigie/hub/relancer sans connexion (C)', sc, 401)
    sc, _, bc = requete(p.pc, 'POST', '/api/vigie/hub/relancer', b'', entetes(p.pc, True, p.jc))
    comparer('vigie/hub/relancer sans hub refusée (C)', (sc, json.loads(bc)['code']), (409, 'no_hub'))
    _, _, bc = requete(p.pc, 'GET', '/api/vigie/hub/relance')
    comparer('vigie/hub/relance sans hub, vide (C)', json.loads(bc)['links'], [])
    # Demande de nouvelle moyenne au hub (document 23, propre au C) : absente du Rust, connexion
    # demandée, motif contrôlé, refusée sans hub.
    corps = json.dumps({'reason': 'antenna_moved'}).encode()
    sr, _, _ = requete(p.pr, 'POST', '/api/vigie/hub/moyenne', corps, entetes(p.pr, False, None))
    with JUGE.fait_du_rust('routes Vigie absentes du Rust'):
        comparer('vigie/hub/moyenne (POST) absente du Rust', sr, 404)
    sc, _, _ = requete(p.pc, 'POST', '/api/vigie/hub/moyenne', corps, entetes(p.pc, False, None))
    comparer('vigie/hub/moyenne sans connexion (C)', sc, 401)
    sc, _, bc = requete(p.pc, 'POST', '/api/vigie/hub/moyenne', json.dumps({'reason': 'moved'}).encode(),
                        entetes(p.pc, True, p.jc))
    comparer('vigie/hub/moyenne motif hors liste (C)', (sc, json.loads(bc)['code']), (422, 'invalid_reason'))
    sc, _, bc = requete(p.pc, 'POST', '/api/vigie/hub/moyenne',
                        json.dumps({'reason': 'other', 'comment': 'deux\nlignes'}).encode(), entetes(p.pc, True, p.jc))
    comparer('vigie/hub/moyenne commentaire sur deux lignes (C)', (sc, json.loads(bc)['code']), (422, 'invalid_comment'))
    sc, _, bc = requete(p.pc, 'POST', '/api/vigie/hub/moyenne', json.dumps({'reason': 'other', 'x': 1}).encode(),
                        entetes(p.pc, True, p.jc))
    comparer('vigie/hub/moyenne champ inconnu (C)', (sc, json.loads(bc)['code']), (422, 'payload_fields'))
    sc, _, bc = requete(p.pc, 'POST', '/api/vigie/hub/moyenne', corps, entetes(p.pc, True, p.jc))
    comparer('vigie/hub/moyenne sans hub refusée (C)', (sc, json.loads(bc)['code']), (409, 'no_hub'))
    _, _, bc = requete(p.pc, 'GET', '/api/vigie/hub/moyenne')
    comparer('vigie/hub/moyenne sans hub, vide (C)', json.loads(bc)['links'], [])
    _, _, bc = requete(p.pc, 'GET', '/api/vigie/rovers')
    v = json.loads(bc)
    comparer('vigie/rovers : connus, aucun rover pendant le banc (C)', (v['known'], v['rovers']), (True, []))
    sc, _, bc = requete(p.pc, 'GET', '/api/vigie/references', None, entetes(p.pc, False, None))
    comparer('vigie/references hors connexion : ni relevé ni coordonnées (C)', (sc, json.loads(bc)['code']), (401, 'login_required'))
    _, _, bc = requete(p.pc, 'GET', '/api/vigie/references', None, entetes(p.pc, True, p.jc))
    v = json.loads(bc)
    direct, _, brut = requete(p.pc, 'GET', '/api/vigie/references')
    comparer('vigie/references : accès local identique à la session', (direct, json.loads(brut)), (200, v))
    comparer('vigie/references : coordonnées une fois connecté (C)',
             all(isinstance(e['llh'], list) for e in v['entries']), True)
    _, _, bc = requete(p.pc, 'GET', '/api/vigie')
    v = json.loads(bc)
    comparer('vigie : un récepteur par chaîne, 4 au plus (C)', (v['receivers'], v['max_receivers']),
             (len(v['pipelines']), 4))
    sc, _, _ = requete(p.pc, 'POST', '/api/vigie/settings', b'{"historiques":false}',
                       {k: v for k, v in entetes(p.pc, True, p.jc).items() if k != 'Content-Type'})
    comparer('vigie/settings sans Content-Type (C)', sc, 415)
    # Vigie, pages Diagnostics : « Relancer le bilan », propre au C ; jamais lancé pendant le
    # banc (le bilan écrirait ses fichiers), seulement refusé sans connexion.
    sr, _, _ = requete(p.pr, 'POST', '/api/diagnostics/run', b'{}', entetes(p.pr, False, None))
    with JUGE.fait_du_rust('routes Vigie absentes du Rust'):
        comparer('diagnostics/run absente du Rust', sr, 404)
    sc, _, bc = requete(p.pc, 'POST', '/api/diagnostics/run', b'{}', entetes(p.pc, False, None))
    comparer('diagnostics/run sans connexion (C)', (sc, json.loads(bc)['code']), (401, 'login_required'))
    sc, _, _ = requete(p.pc, 'GET', '/api/diagnostics/run')
    comparer('diagnostics/run en GET refusée (C)', sc, 405)
    # Groupe « Réglages » (page Vigie) : routes d'écriture propres au C ; rien n'est écrit pendant le
    # banc (sans connexion, ou refusé avant toute écriture).
    v = json.loads(requete(p.pc, 'GET', '/api/vigie/reglages')[2])
    comparer('vigie/reglages : clés de l\'appairage et de la partie technique (C)',
             (sorted(v['pairing']), sorted(v['technique'])),
             (['flow', 'hubs', 'previews'], ['log_level', 'log_source', 'ntp_servers', 'ntp_source', 'timezone', 'timezone_source']))
    comparer('vigie/reglages : aucune demande d\'appairage en cours (C)', v['pairing']['flow'], None)
    for methode, chemin, corps in [('GET', '/api/vigie/restauration', None),
                                   ('POST', '/api/vigie/restauration/export', b'{"passwords":false}'),
                                   ('POST', '/api/vigie/restauration/apercu', b'{"file_b64":""}'),
                                   ('POST', '/api/vigie/restauration/appliquer', b'{"file_b64":""}'),
                                   ('POST', '/api/vigie/reset', b'{"confirm":true}'),
                                   ('POST', '/api/vigie/settings/apply', b'{"changes":[]}')]:
        sr, _, _ = requete(p.pr, methode, chemin, corps, entetes(p.pr, False, None))
        with JUGE.fait_du_rust('routes Vigie absentes du Rust'):
            comparer(f'{chemin} absente du Rust', sr, 404)
        sc, _, _ = requete(p.pc, methode, chemin, corps, entetes(p.pc, False, None))
        comparer(f'{chemin} sans connexion (C)', sc, 401)
    for chemin, corps, quoi in [('/api/vigie/restauration/apercu', b'{"file_b64":"eyJmb3JtYXQiOiJhdXRyZSJ9"}', 'format inconnu'),
                                ('/api/vigie/reset', b'{"confirm":false}', 'sans confirmation'),
                                ('/api/vigie/settings/apply', b'{"changes":[]}', 'liste vide'),
                                ('/api/vigie/settings/apply', b'{"changes":[{"op":"station_id_set","pipeline":"base","station_id":5000}]}',
                                 'identifiant RTCM 5000'),
                                ('/api/vigie/settings', b'{"duree_jours":400}', 'durée 400 jours')]:
        sc, _, _ = requete(p.pc, 'POST', chemin, corps, entetes(p.pc, True, p.jc))
        comparer(f'{chemin} : {quoi} refusé (C)', sc, 422)
    o2 = dict(entetes(p.pc, True, p.jc), Origin='http://127.0.0.2:8123')
    sc, _, _ = requete(p.pc, 'POST', '/api/vigie/reset', b'{"confirm":true}', o2)
    comparer('vigie/reset depuis un autre site refusé (C)', sc, 403)
    # Groupe « systeme » (pages Vigie Système) : historique des mises à jour, sauvegarde des réglages
    # à la demande (rien n'est écrit pendant le banc : sans connexion ou raison refusée), aperçu de
    # « Faire de la place » (ne supprime rien).
    sr, _, _ = requete(p.pr, 'GET', '/api/vigie/maj')
    with JUGE.fait_du_rust('routes Vigie absentes du Rust'):
        comparer('vigie/maj absente du Rust', sr, 404)
    sc, _, bc = requete(p.pc, 'GET', '/api/vigie/maj')
    comparer('vigie/maj : clés (C)', (sc, sorted(json.loads(bc))), (200, ['entries', 'error', 'hubs', 'offer', 'partial', 'prefs', 'state']))
    # groupe « systeme » (suites) : offre du hub (aucun hub pendant le banc), préférences par défaut,
    # accord refusé sans connexion, sans offre, ou passé par les réglages ; rien n'est changé.
    v = json.loads(bc)
    comparer('vigie/maj : sans hub ni offre, préférences par défaut (C)', (v['hubs'], v['offer'], v['state'], v['prefs']),
             (0, None, None, {'maj_accord': None, 'maj_auto': 'jamais', 'maj_canal': None, 'maj_creneau': None}))
    sr, _, _ = requete(p.pr, 'POST', '/api/vigie/maj', b'{"action":"installer","update_id":1}', entetes(p.pr, False, None))
    with JUGE.fait_du_rust('routes Vigie absentes du Rust'):
        comparer('POST vigie/maj absente du Rust', sr, 404)
    sc, _, _ = requete(p.pc, 'POST', '/api/vigie/maj', b'{"action":"installer","update_id":1}', entetes(p.pc, False, None))
    comparer('POST vigie/maj sans connexion (C)', sc, 401)
    sc, _, bc = requete(p.pc, 'POST', '/api/vigie/maj', b'{"action":"installer","update_id":1}', entetes(p.pc, True, p.jc))
    comparer('POST vigie/maj sans offre du hub (C)', (sc, json.loads(bc)['code']), (409, 'no_offer'))
    sc, _, bc = requete(p.pc, 'POST', '/api/vigie/maj', b'{"action":"tout"}', entetes(p.pc, True, p.jc))
    comparer('POST vigie/maj corps refusé (C)', (sc, json.loads(bc)['code']), (422, 'update_refused'))
    sc, _, bc = requete(p.pc, 'POST', '/api/vigie/settings', b'{"maj_accord":{"update_id":1,"version":"1.0.0"}}',
                        entetes(p.pc, True, p.jc))
    comparer('vigie/settings accord refusé, passe par vigie/maj (C)', (sc, json.loads(bc)['code']), (422, 'settings_refused'))
    sc, _, bc = requete(p.pc, 'POST', '/api/vigie/settings', b'{"journaux_jours":3}', entetes(p.pc, True, p.jc))
    comparer('vigie/settings journaux 3 jours refusé (C)', (sc, json.loads(bc)['code']), (422, 'settings_refused'))
    for e in json.loads(requete(p.pc, 'GET', '/api/vigie/maj')[2])['entries']:
        comparer('vigie/maj : clés d\'une entrée (C)', sorted(e), ['applied_at_utc', 'archived_utc', 'file', 'kind', 'origin',
                                                                   'readable', 'reason', 'update_id', 'version'])
    sr, _, _ = requete(p.pr, 'POST', '/api/vigie/sauvegarde', b'{"why":""}', entetes(p.pr, False, None))
    with JUGE.fait_du_rust('routes Vigie absentes du Rust'):
        comparer('vigie/sauvegarde absente du Rust', sr, 404)
    sc, _, _ = requete(p.pc, 'POST', '/api/vigie/sauvegarde', b'{"why":""}', entetes(p.pc, False, None))
    comparer('vigie/sauvegarde sans connexion (C)', sc, 401)
    sc, _, bc = requete(p.pc, 'POST', '/api/vigie/sauvegarde', b'{"why":"a\\nb"}', entetes(p.pc, True, p.jc))
    comparer('vigie/sauvegarde raison refusée, rien d\'écrit (C)', (sc, json.loads(bc)['code']), (422, 'backup_refused'))
    sc, _, bc = requete(p.pc, 'POST', '/api/vigie/sauvegarde', b'[1]', entetes(p.pc, True, p.jc))
    comparer('vigie/sauvegarde corps refusé (C)', (sc, json.loads(bc)['code']), (422, 'backup_refused'))
    sc, _, _ = requete(p.pc, 'GET', '/api/vigie/sauvegarde?name=station.toml.x', None, entetes(p.pc, False, None))
    comparer('vigie/sauvegarde téléchargement sans connexion (C)', sc, 401)
    for nom in ('../station.toml', 'station.toml', 'station.toml.tmp', 'autre.toml.x'):
        sc, _, bc = requete(p.pc, 'GET', '/api/vigie/sauvegarde?name=' + nom, None, entetes(p.pc, True, p.jc))
        comparer(f'vigie/sauvegarde nom {nom} refusé (C)', (sc, json.loads(bc)['code']), (400, 'bad_query'))
    sc, _, bc = requete(p.pc, 'GET', '/api/vigie/sauvegarde?name=station.toml.absente', None, entetes(p.pc, True, p.jc))
    comparer('vigie/sauvegarde copie absente (C)', sc, 404)
    sc, h, bc = requete(p.pc, 'GET', '/api/vigie/sauvegarde?name=station.toml.avant-reglage-20261101-100000', None,
                        entetes(p.pc, True, p.jc))
    comparer('vigie/sauvegarde copie téléchargée (C)', (sc, h.get('content-type'), h.get('content-disposition'), b'# copie' in bc),
             (200, ['text/plain; charset=utf-8'], ['attachment; filename="station.toml.avant-reglage-20261101-100000"'], True))
    # Accès local sans cookie, mot de passe choisi : regarder reste libre, changer demande une session.
    local = {k: v.replace('{port}', str(p.pc)) for k, v in o.items()}
    for m, route, corps, attendu in [
            ('GET', '/api/vigie/access', None, 200),
            ('GET', '/api/vigie/sauvegarde?name=station.toml.avant-reglage-20261101-100000', None, 401),  # session
            ('POST', '/api/vigie/settings', b'{"inconnu":1}', 401),
            ('POST', '/api/outputs/reconnect', b'', 401),
            ('POST', '/api/records/push/retry', b'', 401),
            ('POST', '/api/records/purge', b'{"older_than_days":0,"confirm":true}', 401),
            ('POST', '/api/vigie/sauvegarde', b'{"why":"a\\nb"}', 401)]:
        sc, _, bc = requete(p.pc, m, route, corps, local)
        comparer(f'{route} : accès local sans cookie', sc, attendu)
        if m == 'POST':    # avec la session : la demande arrive jusqu'à sa route
            sc, _, _ = requete(p.pc, m, route, corps, entetes(p.pc, True, p.jc))
            comparer(f'{route} : session', sc, 200 if corps == b'' else 422)
        sc, _, _ = requete(p.pc, m, route, corps, dict(local, Forwarded='for=127.0.0.1'))
        comparer(f'{route} : refus si demande relayée', sc, 401)
    # jour UTC en cours : jamais supprimé par « Supprimer » (écart voulu : le Rust l'efface, même pendant
    # l'enregistrement) ; dossier d'essai retiré ensuite, pour la comparaison finale des fichiers
    while True:
        jour = datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%d')
        d = os.path.join(p.ports_c[0], 'rinex', jour)
        neuf = not os.path.isdir(d)
        os.makedirs(d, exist_ok=True)
        corps = json.dumps({'pipeline': 'base', 'index': 2, 'path': jour}).encode()
        sc, _, bc = requete(p.pc, 'POST', '/api/records/delete', corps, entetes(p.pc, True, p.jc))
        reste = os.path.isdir(d)
        if neuf and reste:
            os.rmdir(d)
        if jour == datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%d'):  # sinon minuit est passé
            break
    comparer('records/delete du jour en cours refusé (C)', (sc, json.loads(bc).get('code'), reste),
             (409, 'recording_in_progress', True))
    corps = b'{"older_than_days":30,"preview":true}'
    sc, _, _ = requete(p.pc, 'POST', '/api/records/purge', corps, entetes(p.pc, False, None))
    comparer('records/purge aperçu sans connexion (C)', sc, 401)
    sc, _, bc = requete(p.pc, 'POST', '/api/records/purge', corps, entetes(p.pc, True, p.jc))
    v = json.loads(bc)
    comparer('records/purge aperçu : clés (C)', (sc, sorted(v), v.get('preview')),
             (200, ['before_day', 'bytes', 'deleted', 'kept', 'preview'], True))
    for e in v['deleted']:
        comparer('records/purge aperçu : clés d\'un jour (C)', sorted(e), ['bytes', 'day', 'error', 'files', 'index', 'pipeline'])
    sc, _, _ = requete(p.pc, 'POST', '/api/records/purge', b'{"older_than_days":30,"preview":1}', entetes(p.pc, True, p.jc))
    comparer('records/purge aperçu mal écrit refusé (C)', sc, 422)


# ---- SNMP (agent en lecture seule, v1/v2c) -------------------------------------------------
def ber_len(n):
    if n < 0x80:
        return bytes([n])
    b = n.to_bytes((n.bit_length() + 7) // 8, 'big')
    return bytes([0x80 | len(b)]) + b


def tlv(t, body):
    return bytes([t]) + ber_len(len(body)) + body


def ber_int(v):
    n = 1
    while not (-(1 << (8 * n - 1)) <= v < (1 << (8 * n - 1))):
        n += 1
    return tlv(0x02, v.to_bytes(n, 'big', signed=True))


def ber_oid(o):
    arcs = [o[0] * 40 + o[1]] + list(o[2:])
    b = bytearray()
    for a in arcs:
        t = [a & 0x7f]
        a >>= 7
        while a:
            t.append(0x80 | (a & 0x7f))
            a >>= 7
        b += bytes(reversed(t))
    return tlv(0x06, bytes(b))


def snmp_req(version, comm, pdu, rid, a, b, oids):
    vbl = b''.join(tlv(0x30, ber_oid(o) + b'\x05\x00') for o in oids)
    p = ber_int(rid) + ber_int(a) + ber_int(b) + tlv(0x30, vbl)
    return tlv(0x30, ber_int(version) + tlv(0x04, comm) + tlv(pdu, p))


def ber_read(b, i):
    t = b[i]
    l = b[i + 1]
    i += 2
    if l & 0x80:
        k = l & 0x7f
        l = int.from_bytes(b[i:i + k], 'big')
        i += k
    return t, b[i:i + l], i + l


def ber_seq(b):
    out, i = [], 0
    while i < len(b):
        t, v, i = ber_read(b, i)
        out.append((t, v))
    return out


def oid_de(v):
    arcs, x = [], 0
    for c in v:
        x = (x << 7) | (c & 0x7f)
        if not c & 0x80:
            arcs.append(x)
            x = 0
    f = arcs[0]
    return tuple([min(f // 40, 2), f - 40 * min(f // 40, 2)] + arcs[1:])


RACINE_OID = (1, 3, 6, 1, 4, 1, 8072, 9999, 9999, 1)
SYS = (1, 3, 6, 1, 2, 1, 1)
VOLATILS_OID = {SYS + (3, 0)} | {RACINE_OID + (1, k, 0) for k in (2, 3, 4, 5, 6, 7, 8, 9)}


def snmp_forme(r):
    """Réponse décodée ; valeurs des objets mesurés (horloge, machine, alertes) masquées."""
    if r is None:
        return None
    top = ber_seq(r)
    msg = ber_seq(top[0][1])
    pdu_t, pdu = msg[2]
    p = ber_seq(pdu)
    vbs = []
    for _, vb in ber_seq(p[3][1]):
        (_, o), (t, v) = ber_seq(vb)
        o = oid_de(o)
        if o in VOLATILS_OID or o[:len(RACINE_OID) + 1] == RACINE_OID + (3,):
            v = '<mesure>'
        vbs.append((o, t, v))
    return (msg[0][1], msg[1][1], pdu_t, p[0][1], p[1][1], p[2][1], vbs)


def snmp_echange(port, paquet):
    u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    u.settimeout(0.5 * LENT)
    try:
        u.sendto(paquet, ('127.0.0.1', port))
        r, _ = u.recvfrom(4096)
        return r
    except socket.timeout:
        return None
    finally:
        u.close()


# Description SNMP (sysDescr, 1.3.6.1.2.1.1.1.0) : « RTKC Station <version> (<édition>) » pour le
# programme unique (règle du nom servi, 17/12/2026), « Station de RTK Community <version> (<édition>) » pour le
# Rust. Seul endroit où cet écart est admis : vérifié exactement, puis ramené au Rust ; tout le reste
# de la réponse (autres objets, version, communauté, PDU, erreurs) est comparé tel quel.
DESCR_RUST, DESCR_C = b'Station de RTK Community ', b'RTKC Station '


def snmp_nom(nom, fr, fc, cmp=None):
    """Rend fc avec la description du C ramenée à celle du Rust, après l'avoir vérifiée (par `cmp`,
    `comparer` du banc par défaut)."""
    cmp = cmp or comparer
    if not fr or not fc or len(fr[6]) != len(fc[6]):
        return fc
    vbs = list(fc[6])
    for k, ((o_r, t_r, v_r), (o_c, t_c, v_c)) in enumerate(zip(fr[6], fc[6])):
        if o_r == o_c == SYS + (1, 0) and t_r == t_c == 0x04:
            cmp(f'{nom} : description (Rust, ancien nom ; C, nouveau ; même suite)', (True, True, v_r[len(DESCR_RUST):]),
                (v_r.startswith(DESCR_RUST), v_c.startswith(DESCR_C), v_c[len(DESCR_C):]))
            if v_r.startswith(DESCR_RUST) and v_c.startswith(DESCR_C) and v_r[len(DESCR_RUST):] == v_c[len(DESCR_C):]:
                vbs[k] = (o_c, t_c, v_r)
    return fc[:6] + (vbs,)


def essai_snmp_nom():
    """L'outil de l'écart de la description : un vrai couple ramené à l'égalité, sans écart ;
    contre-épreuve : un C qui garde l'ancien nom, ou dont la version diffère, reste en écart."""
    d, loc = SYS + (1, 0), (SYS + (5, 0), 0x04, b'x')
    r = (b'\x01', b'c', 0xa2, b'\x07', b'\x00', b'\x00', [(d, 0x04, b'Station de RTK Community 0.1.0 (station)'), loc])

    def essai(descr_c):
        vus = []
        rendu = snmp_nom('essai snmp_nom', r, r[:6] + ([(d, 0x04, descr_c), loc],), lambda _n, a, b: vus.append(a != b))
        return any(vus) or rendu != r
    with JUGE.auto_essai('snmp_nom'):
        comparer('essai snmp_nom : vrai couple ramené, contre-épreuves en écart', (False, True, True),
                 (essai(b'RTKC Station 0.1.0 (station)'), essai(b'Station de RTK Community 0.1.0 (station)'), essai(b'RTKC Station 0.1.1 (station)')))


def snmp_banc(sr, sc):
    c = b'communaute-du-banc'
    g, gn, gb, st = 0xa0, 0xa1, 0xa5, 0xa3
    demandes = [
        ('get system', snmp_req(1, c, g, 7, 0, 0, [SYS + (k, 0) for k in (1, 2, 4, 5, 6, 7)])),
        ('get v1 system', snmp_req(0, c, g, 8, 0, 0, [SYS + (1, 0), SYS + (5, 0)])),
        ('get scalaires', snmp_req(1, c, g, 9, 0, 0, [RACINE_OID + (1, 1, 0), RACINE_OID + (1, 10, 0)])),
        ('get chaînes', snmp_req(1, c, g, 10, 0, 0, [RACINE_OID + (2, 1, k, i) for k in (1, 2, 3, 4, 7, 8) for i in (1, 2, 3)])),
        ('get absent v2c', snmp_req(1, c, g, 11, 0, 0, [SYS + (9, 0), SYS + (1, 1), (1, 3, 6, 1, 6)])),
        ('get absent v1', snmp_req(0, c, g, 12, 0, 0, [SYS + (1, 0), SYS + (9, 0)])),
        ('getnext racine', snmp_req(1, c, gn, 13, 0, 0, [RACINE_OID, RACINE_OID + (2,)])),
        ('getnext fin v2c', snmp_req(1, c, gn, 14, 0, 0, [(2, 999)])),
        ('getnext fin v1', snmp_req(0, c, gn, 15, 0, 0, [(2, 999)])),
        ('getbulk', snmp_req(1, c, gb, 16, 1, 25, [SYS, RACINE_OID + (2, 1)])),
        ('getbulk v1', snmp_req(0, c, gb, 17, 0, 5, [SYS])),
        ('getbulk gros', snmp_req(1, c, gb, 18, 0, 1000, [(1, 3)])),
        ('set v2c', snmp_req(1, c, st, 19, 0, 0, [SYS + (5, 0)])),
        ('set v1', snmp_req(0, c, st, 20, 0, 0, [SYS + (5, 0)])),
        ('mauvaise communauté', snmp_req(1, b'public', g, 21, 0, 0, [SYS + (1, 0)])),
        ('version 3', snmp_req(3, c, g, 22, 0, 0, [SYS + (1, 0)])),
        ('tronqué', snmp_req(1, c, g, 23, 0, 0, [SYS + (1, 0)])[:-3]),
        ('vide', b''),
    ]
    # Attendre que les deux répondeurs SNMP soient prêts (sous valgrind, le C met plus
    # longtemps à ouvrir son port) : sondes en lecture seule, non comparées.
    sonde = snmp_req(1, c, g, 6, 0, 0, [SYS + (1, 0)])
    for port in (sr, sc):
        fin = time.time() + 60 * LENT
        while snmp_echange(port, sonde) is None:
            if time.time() > fin:
                break
    # Parcours GETNEXT de tout l'arbre (60 pas au plus).
    for nom, paquet in demandes:
        fr = snmp_forme(snmp_echange(sr, paquet))
        if os.environ.get('BANC_VERBEUX'):
            print(f'snmp {nom} : {str(fr)[:160]}')
        # écart voulu de la description (au rejeu figé : jugé contre le relevé du Rust de la référence)
        JUGE.ecart('description SNMP', lambda r, c, cmp, n=nom: (r, snmp_nom(f'snmp {n}', r, c, cmp)),
                   f'snmp {nom}', fr, snmp_forme(snmp_echange(sc, paquet)), comparer)
    o_r = o_c = (1, 3)
    for k in range(60):
        rr = snmp_forme(snmp_echange(sr, snmp_req(1, c, gn, 100 + k, 0, 0, [o_r])))
        rc = snmp_forme(snmp_echange(sc, snmp_req(1, c, gn, 100 + k, 0, 0, [o_c])))
        JUGE.ecart('description SNMP', lambda r, c, cmp, k=k: (r, snmp_nom(f'snmp parcours {k}', r, c, cmp)),
                   f'snmp parcours {k}', rr, rc, comparer)
        if not rr or not rc or not rr[6] or rr[6][0][1] == 0x82:
            break
        o_r, o_c = rr[6][0][0], rc[6][0][0]



def essai_port_entier():
    """Le port d'essai n'est remplacé que s'il est un nombre entier à lui seul : jamais un morceau
    d'un nombre plus long (port 44073 tiré dans la CI de #315, au milieu de 18446744073709551615 dans
    la réponse « sortie … inconnue » de la Station C : faux écart)."""
    comparer('masquer_ports : port 44073 dans 18446744073709551615', {'error': 'sortie 18446744073709551615 inconnue, 127.0.0.1:<port>'},
             masquer_ports({'error': 'sortie 18446744073709551615 inconnue, 127.0.0.1:44073'}, (44073,)))


def tout_pro_c():
    """Plus de mode simple/pro (16/12/2026), propre à la Station C : le Rust ne connaît pas ce
    comportement. Vérifié sur la Station C seule : /api/settings dit « pro », sans carte du mode, et
    sans ajout automatique ; l'ancien réglage `mode_set` est refusé sans toucher au fichier ; un
    ancien station.toml avec `mode = "simple"` démarre et reste complet (pro)."""
    port, port2, snmp = port_libre(), port_libre(), port_udp_libre()
    d = preparer('c-mode', port, port2, False, snmp)
    toml = os.path.join(d, 'station.toml')
    with open(toml, 'rb') as f:
        avant = f.read()
    o = {'Origin': f'http://127.0.0.1:{port}', 'Content-Type': 'application/json'}

    def reglages():
        _, _, b = requete(port, 'GET', '/api/settings')
        v = json.loads(b)
        return v.get('mode'), 'mode_setting' in v, v.get('auto_receivers'), v.get('max_outputs')

    # Ancien fichier avec une clé `mode = "simple"` : acceptée, sans effet.
    with open(toml, 'wb') as f:
        f.write(b'mode = "simple"\n' + avant)
    proc = lancer(CBIN, d, port, PREFIXE)
    try:
        comparer('tout pro : ancienne clé mode = "simple" acceptée, reste pro (C)', reglages(), ('pro', False, False, None))
        _, e, _ = requete(port, 'POST', '/api/login/setup', b'{"password":"motdepasse-long"}', o)
        jeton = None
        for v in e.get('set-cookie', []):
            m = re.search(r'rtkc_session=([^;]*);', v)
            if m:
                jeton = m.group(1)
        h = dict(o)
        h['Cookie'] = f'rtkc_session={jeton}'
        corps = json.dumps({'change': {'op': 'mode_set', 'mode': 'simple'}}).encode()
        st, _, b = requete(port, 'POST', '/api/settings/apply', corps, h)
        with open(toml, 'rb') as f:
            apres = f.read()
        comparer(f'tout pro : mode_set refusé, fichier inchangé (C) {b[:160]!r}', (st, apres), (422, b'mode = "simple"\n' + avant))
    finally:
        proc.send_signal(signal.SIGTERM)
        try:
            proc.wait(timeout=20)
        except subprocess.TimeoutExpired:
            proc.kill()


def premier_mot_de_passe(r, c, cmp):
    """Écart voulu : le premier mot de passe choisi écrit que l'accès local reste libre (acces-local.json)."""
    c = dict(c)
    cmp('premier mot de passe : accès local gardé', c.pop('acces-local.json', None), ('0o600', b'{"required":false}\n'))
    return r, c


def main():
    essai_port_entier()
    essai_snmp_nom()
    essai_racine_vigie()
    essai_nom_servi()
    essai_conseil_repere()
    essai_controle_rinex()
    essai_port_libre()
    essai_forme_json()
    essai_date_ecrite()
    os.makedirs(RACINE)
    try:
        for protegee in (False, True):
            pr, pc, pr2, pc2 = port_libre(), port_libre(), port_libre(), port_libre()
            sr, sc = port_udp_libre(), port_udp_libre()
            dr = preparer(f'r{int(protegee)}', pr, pr2, protegee, sr)
            dc = preparer(f'c{int(protegee)}', pc, pc2, protegee, sc)
            prs = lancer(RUST, dr, pr, [])
            pcs = lancer(CBIN, dc, pc, PREFIXE)
            try:
                MDP_CHOISI.clear()
                p = Paire(pr, pc, (dr, pr, pr2, sr), (dc, pc, pc2, sc))
                if not protegee:
                    for port in (pr, pc):
                        attendre_second_releve(port)
                    snmp_banc(sr, sc)
                if protegee:
                    for c in ['/', '/api/config', '/api/journal/etats', '/ui/common.js', '/api/login', '/pairing',
                              '/api/inconnue', '/health', '/api/status', '/api/position']:
                        p.appel(f'protégé {c}', 'GET', c)
                    p.appel('protégé basic', 'GET', '/api/config', None, {'Authorization': 'Basic dTp4'})
                else:
                    scenario(p)
            finally:
                for proc in (prs, pcs):
                    proc.send_signal(signal.SIGTERM)
                for proc in (prs, pcs):
                    try:
                        proc.wait(timeout=20)
                    except subprocess.TimeoutExpired:
                        proc.kill()
            nom = f'fichiers (lecture protégée : {protegee})'
            if protegee:
                comparer(nom, fichiers(dr), fichiers(dc))
            else:
                JUGE.ecart('premier mot de passe', premier_mot_de_passe, nom, fichiers(dr), fichiers(dc), comparer)
        JUGE.propre_au_c(tout_pro_c)
        COMPTE['ecarts'] += JUGE.fin(COMPTE['ecarts'])
        print(f"banc API : {COMPTE['comparaisons']} comparaisons, {COMPTE['ecarts']} écarts")
    finally:
        shutil.rmtree(RACINE, ignore_errors=True)
    sys.exit(1 if COMPTE['ecarts'] else 0)


JUGE = charger_gel().juge('api', globals())
main()

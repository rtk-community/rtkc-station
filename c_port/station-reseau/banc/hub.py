"""Banc de la liaison au hub (lot A, tranche 2, `hub.rs`, `hub/telemetry.rs`) : l'exécutable Rust et
l'exécutable C, chacun avec son propre faux hub (HTTP sur la boucle locale, ou HTTPS signé par une
AC du banc), reçoivent la même configuration `[[hub]]`. Sont comparés : les requêtes reçues par
chaque faux hub (par chemin, octets compris), l'état de la liaison dans `/api/status`, le journal
des échanges (`/api/hub/exchanges`) et le curseur `hub-events.json`. Masqués (forme vérifiée) :
dates, durées, identifiants tirés au hasard (`Idempotency-Key`, `sample_id`, `report_id`), mesures
de la machine dans la télémétrie, échéance du prochain essai (hasard du recul), ports.
Écart voulu, propre au C, vérifié puis ramené au Rust : l'agent HTTP « RTKCStation/0.1.0 » (agent_http).

Scénarios « hub-coupe » : le faux hub garde ses connexions ouvertes (HTTP/1.1 sans
`connection: close`), puis il est « coupé et relancé » après quelques réponses : toute connexion
ouverte avant la coupure reçoit une fin brutale (RST) à la requête suivante, comme derrière un
tunnel tombé. Une Station qui réutilise une telle connexion se voit (« connexion morte
réutilisée ») ; les deux exécutables doivent ouvrir une connexion neuve par requête.

Usage : python3 -I banc/hub.py <rtkc-station Rust> <rtkc-station C> [préfixe C…]"""
import http.client
import importlib.util
import json
import os
import re
import shutil
import signal
import socket
import ssl
import struct
import subprocess
import sys
import threading
import time

RACINE = f'/tmp/essai-0/sr-hub-{os.getpid():07d}'
COMPTE = {'comparaisons': 0, 'ecarts': 0}
PKI = {}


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
    for nom in ('ac', 'autre'):
        run('openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', f'{d}/{nom}.key', '-out',
            f'{d}/{nom}.pem', '-days', '2', '-subj', f'/CN=AC {nom} du banc')
    run('openssl', 'req', '-newkey', 'rsa:2048', '-nodes', '-keyout', f'{d}/hub.key', '-out', f'{d}/hub.csr', '-subj',
        '/CN=127.0.0.1')
    with open(f'{d}/ext.cnf', 'w') as f:
        f.write('subjectAltName=IP:127.0.0.1\nbasicConstraints=critical,CA:FALSE\n')
    run('openssl', 'x509', '-req', '-in', f'{d}/hub.csr', '-CA', f'{d}/ac.pem', '-CAkey', f'{d}/ac.key',
        '-CAcreateserial', '-out', f'{d}/hub.pem', '-days', '2', '-extfile', f'{d}/ext.cnf')
    PKI.update(ac=f'{d}/ac.pem', autre=f'{d}/autre.pem', cert=f'{d}/hub.pem', key=f'{d}/hub.key')


def jrep(code, corps, entetes=b''):
    b = corps if isinstance(corps, bytes) else json.dumps(corps, ensure_ascii=False, separators=(',', ':')).encode()
    raison = {200: 'OK', 201: 'Created', 202: 'Accepted', 204: 'No Content', 401: 'Unauthorized', 403: 'Forbidden',
              404: 'Not Found', 409: 'Conflict', 410: 'Gone', 500: 'Internal Server Error',
              503: 'Service Unavailable'}.get(code, 'X')
    return (b'HTTP/1.1 %d %s\r\ncontent-type: application/json\r\ncontent-length: %d\r\nconnection: close\r\n'
            % (code, raison.encode(), len(b))) + entetes + b'\r\n' + b


META = {'api_version': '1.0', 'hub_instance_id': 'hub-banc', 'station_features': ['ssr_mode'], 'name': 'Hub du banc'}
STATUS = {'mountpoint': 'BANC0', 'source': {'source_generation': 3}, 'features': [], 'stale_after_s': 30,
          'state': 'ok', 'token': 'jamais', 'note': 'jeton st1.banc.secret dans le texte'}
NORMAL = {
    '/api/v1/meta': [jrep(200, META)],
    '/api/v1/station/status': [jrep(200, STATUS)],
    '/api/v1/station/generations': [jrep(200, {'source_generation': 3})],
    '/api/v1/station/position-check': [jrep(200, {'verdict': 'ok', 'delta_m': 0.004})],
    '/api/v1/station/stream-advice': [jrep(200, {'advice': []})],
    '/api/v1/station/metadata': [jrep(200, {'antenna': None})],
    '/api/v1/station/update': [jrep(200, {'plan': None})],
    'PUT /api/v1/station/metadata': [jrep(200, {'revision': 7})],
    '/api/v1/station/telemetry': [jrep(202, {'accepted': True})],
    '/api/v1/reports': [jrep(202, {'accepted': True})],
    'events': [jrep(200, {'hub_instance_id': 'hub-banc', 'oldest_available_seq': 1, 'last_seq': 2, 'next_after': 2,
                          'events': [{'seq': 1, 'type': 'hello'}, {'seq': 2, 'type': 'state_changed'}]}), 'attente'],
}


class FauxHub:
    def __init__(self, scripts, tls=False, coupe_apres=0):
        self.scripts = {k: list(v) for k, v in scripts.items()}
        self.recu = {}
        # Coupure simulée (scénarios « hub-coupe ») : connexions gardées ouvertes ; après
        # `coupe_apres` réponses, celles ouvertes jusque-là sont mortes (RST à la requête suivante).
        self.coupe_apres = coupe_apres
        self.verrou = threading.Lock()
        self.servies = 0
        self.generation = 0
        self.l = socket.socket()
        self.l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.l.bind(('127.0.0.1', 0))
        self.l.listen(32)
        self.port = self.l.getsockname()[1]
        self.ctx = None
        if tls:
            self.ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            self.ctx.load_cert_chain(PKI['cert'], PKI['key'])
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
        generation = self.generation
        try:
            if self.ctx:
                try:
                    c = self.ctx.wrap_socket(c, server_side=True)
                except (ssl.SSLError, OSError):
                    self.recu.setdefault('<tls refusé>', []).append(b'')
                    c.close()
                    return
            c.settimeout(60)
            while self.requete(c, generation):
                pass
        except OSError:
            pass
        finally:
            try:
                c.close()
            except OSError:
                pass

    def requete(self, c, generation):
        """Sert une requête ; vrai si la connexion reste ouverte pour la suivante."""
        data = b''
        while b'\r\n\r\n' not in data:
            x = c.recv(65536)
            if not x:
                return False
            data += x
        if generation != self.generation:
            # connexion d'avant la coupure, réutilisée : fin brutale, requête non servie
            self.recu.setdefault('<connexion morte réutilisée>', []).append(b'')
            c.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack('ii', 1, 0))
            return False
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
            f'PUT {chemin}' if methode == 'PUT' else chemin)
        self.recu.setdefault(cle, []).append(tete + b'\r\n\r\n' + corps)
        script = self.scripts.get(cle, [jrep(404, {'code': 'not_found', 'error': 'inconnu du faux hub'})])
        r = script.pop(0) if len(script) > 1 else script[0]
        if r == 'attente':
            self.fin.wait(120)
            return False
        if r == 'ferme':
            return False
        if not self.coupe_apres:
            c.sendall(r)
            return False
        c.sendall(r.replace(b'connection: close\r\n', b''))
        with self.verrou:
            self.servies += 1
            if self.servies == self.coupe_apres:
                self.generation += 1
        return True


BASE = '''[station]
name = "Banc hub"

[api]
listen = "127.0.0.1:{port}"

[[pipeline]]
id = "base"
enabled = false

[pipeline.station]
station_id = 1234
ecef = [4201000.5, 177000.25, 4779000.75]
antenna = "TRM59800.00     NONE"
antenna_serial = "5000"
antenna_height_m = 1.5
receiver = "SEPT MOSAIC-X5"

[[pipeline.input]]
kind = "file"
path = "/dev/null"

[[pipeline.output]]
kind = "ntrip"
host = "127.0.0.1"
port = 9
mountpoint = "BANC0"
password_file = "secrets/caster"

[[hub]]
{hub}
'''


def lancer(binaire, dossier, port, prefixe, extra=None):
    env = dict(os.environ)
    env['RUST_LOG'] = 'warn'
    env.update(extra or {})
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


def requete(port, chemin):
    c = http.client.HTTPConnection('127.0.0.1', port, timeout=30)
    try:
        c.request('GET', chemin, headers={'Host': f'127.0.0.1:{port}'})
        r = c.getresponse()
        return json.loads(r.read())
    finally:
        c.close()


UUID = re.compile(rb'[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}')
DATE = re.compile(rb'\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(\.\d+)?Z')


class Station:
    def __init__(self, nom, binaire, prefixe, hub, faux, fichiers, extra=None):
        self.dir = os.path.join(RACINE, nom)
        os.makedirs(os.path.join(self.dir, 'secrets'), mode=0o700)
        self.port = port_libre()
        self.faux = faux
        with open(os.path.join(self.dir, 'station.toml'), 'w') as f:
            f.write(BASE.format(port=self.port, hub=hub.format(h=faux.port, ac=PKI['ac'], autre=PKI['autre'])))
        fichiers = dict({'secrets/caster': 'motdepasse\n', 'secrets/hub': 'st1.banc.secret\n'}, **fichiers)
        for chemin, contenu in fichiers.items():
            p = os.path.join(self.dir, chemin)
            with open(p, 'w') as f:
                f.write(contenu)
            os.chmod(p, 0o600)
        self.ports = [self.dir, str(faux.port), str(self.port)]
        self.proc = lancer(binaire, self.dir, self.port, prefixe, extra)

    def masquer(self, b):
        if isinstance(b, str):
            b = b.encode()
        for p in self.ports:
            # port entier seulement, jamais un morceau d'un nombre plus long (garde des chiffres des deux côtés)
            b = re.sub(rb'(?<![0-9])(?<![0-9]\.)' + p.encode() + rb'(?![0-9])(?!\.[0-9])', b'<port>', b)
        b = UUID.sub(b'<uuid>', b)
        b = DATE.sub(b'<date>', b)
        return b

    def arret(self):
        self.faux.fin.set()
        self.proc.send_signal(signal.SIGTERM)
        try:
            self.proc.wait(timeout=20)
        except subprocess.TimeoutExpired:
            self.proc.kill()


def masque_requete(st, b):
    tete, _, corps = st.masquer(b).partition(b'\r\n\r\n')
    if corps.startswith(b'{'):
        v = json.loads(corps)
        # La longueur du corps dépend des mesures de la machine (chiffres de la charge, de la mémoire,
        # du temps de marche), relevées à deux moments par les deux Stations : en direct comme au
        # banc figé, elle est vérifiée sur le corps réellement reçu, puis masquée (faux écart vu sous
        # valgrind le 23/12/2026 : 649 contre 648 octets, mêmes champs).
        mesures = 'host' in v
        if 'host' in v:  # télémétrie : mesures de la machine (forme vérifiée)
            v['host'] = sorted(v['host'])
            if JUGE.actif:
                JUGE.declarer('longueur propre à la machine', 'content-length de la télémétrie')
        if 'platform' in v:
            v['platform'] = len(v['platform'])
        if mesures or isinstance(v.get('agents'), dict) and v['agents'].get('steps', 0) >= 1:
            if isinstance(v.get('agents'), dict) and v['agents'].get('steps', 0) >= 1:
                v['agents']['steps'] = '<n>'  # pas faits avant l'envoi : rythme de chaque exécutable
            # Le nombre de pas change la taille du corps : la longueur annoncée est vérifiée
            # sur le corps réellement reçu, puis masquée.
            brut = b.partition(b'\r\n\r\n')[2]
            lignes = tete.split(b'\r\n')
            for i, l in enumerate(lignes):
                k, _, n = l.partition(b':')
                if k.strip().lower() == b'content-length' and int(n) == len(brut):
                    lignes[i] = k + b': <n>'
            tete = b'\r\n'.join(lignes)
        corps = json.dumps(v, sort_keys=True, ensure_ascii=False).encode()
    return tete, corps


def masque_etat(st, v):
    v = json.loads(st.masquer(json.dumps(v, ensure_ascii=False)).decode())
    for r in v.get('resources', {}).values():
        r['fetched_ms'] = '<ms>'
    if v.get('next_try_ms') is not None:
        v['next_try_ms'] = '<ms>'
    return v


def masque_echanges(st, v):
    v = json.loads(st.masquer(json.dumps(v, ensure_ascii=False)).decode())
    for e in v:
        e['ms'] = '<ms>'
        if e.get('path') == '/api/v1/station/telemetry' and isinstance(e.get('sent'), int) and e['sent'] > 0:
            e['sent'] = '<n>'  # dépend du nombre de pas des agents ; corps comparé à part
    return v


def masque_agents(st, v):
    v = json.loads(st.masquer(json.dumps(v, ensure_ascii=False)).decode())
    if v.get('steps', 0) >= 3:
        v['steps'] = '<n>'
    return v


def sans_machine(cle, recus):
    """Banc figé seulement (BANC_GEL) : les rapports de surveillance de la machine (« charge de … sur
    5 min », code station_core::monitor) dépendent de la charge de la machine du banc au moment du
    passage ; côte à côte, les deux Stations les voyaient ensemble, figés ils viendraient ou non selon
    la machine. Ils sont retirés aux deux places. Leur calcul est couvert par le corpus du socle."""
    if not JUGE.actif or cle != '/api/v1/reports':
        return recus
    JUGE.declarer('rapport propre à la machine', 'station_core::monitor')
    return [x for x in recus if b'"station_core::monitor"' not in x]


def releve(s, cible, attente, agents=False):
    """Attend que la liaison ait fait `cible` requêtes (boucle principale), puis relève l'état et les
    échanges et arrête la station : chaque exécutable est jugé au même point de sa propre marche,
    quelle que soit sa vitesse (valgrind)."""
    fin = time.time() + 90
    debut = time.time()
    while True:
        h = requete(s.port, '/api/status')['hubs']
        if (cible and h and h[0]['requests'] >= cible) or (not cible and time.time() - debut >= attente) or \
                time.time() > fin:
            break
        time.sleep(0.1)
    # les événements et les rapports vont à leur propre rythme : un instant pour les laisser finir
    time.sleep(attente if cible else 0)
    ag = None
    if agents:
        # agents : au moins trois pas, puis la première télémétrie acceptée (résumé des agents)
        while time.time() < fin + 60:
            h = requete(s.port, '/api/status')['hubs']
            if h and h[0]['telemetry_sent'] >= 1 and requete(s.port, '/api/agents')['steps'] >= 3:
                break
            time.sleep(0.1)
        ag = requete(s.port, '/api/agents')
    etat = requete(s.port, '/api/status')['hubs']
    ech = requete(s.port, '/api/hub/exchanges?n=400')['exchanges']
    s.arret()
    return etat, ech, ag


def scenario(nom, hub, scripts, cible, fichiers=None, tls=False, attente=0.5, agents=False, attendu=None,
             coupe_apres=0, deplace=False):
    paire = []
    for qui, binaire, prefixe in (('r', RUST, []), ('c', CBIN, PREFIXE)):
        paire.append(Station(f'{nom}-{qui}', binaire, prefixe, hub, FauxHub(scripts, tls, coupe_apres), fichiers or {},
                             {'STATION_AGENTS_STEP_S': '1'} if agents else None))
    res = [None, None]
    try:
        fils = [threading.Thread(target=lambda k=k: res.__setitem__(k, releve(paire[k], cible, attente, agents)))
                for k in (0, 1)]
        for f in fils:
            f.start()
        for f in fils:
            f.join()
    finally:
        for s in paire:
            if s.proc.poll() is None:
                s.arret()
    (er, xr, ar), (ec, xc, ac) = res
    if agents:
        x, y = masque_agents(paire[0], ar), masque_agents(paire[1], ac)
        if deplace:
            JUGE.ecart('verdict de position du hub', lambda r, c, cmp: (sans_constat_deplace(f'{nom} : agents', r, c, cmp), c),
                       f'{nom} : agents', x, y, comparer)
        else:
            comparer(f'{nom} : agents', x, y)
        # ce qui doit se voir des deux côtés : résumé dans la télémétrie, contexte du réseau lu ; verdict
        # « moved » du hub devenu constat de l'agent position dans le Rust seulement (`deplace`)
        for st, a in zip(paire, (ar, ac)):
            t = [json.loads(x.partition(b'\r\n\r\n')[2]) for x in st.faux.recu.get('/api/v1/station/telemetry', [])]
            vu = (bool(t) and 'agents' in t[0], a['fleet'] is not None,
                  any(f['agent'] == 'position' for f in a['findings']))
            p = f'{nom} : attendu ({st.dir[-1]})'
            if deplace and not JUGE.geler and (JUGE.rejeu or st is paire[1]):
                # place tenue par le C : tout pareil, sauf le constat de position, absent
                sans = lambda r: tuple(r[:2]) + (False,)
                JUGE.ecart('verdict de position du hub', lambda r, c, cmp: (sans(r), c), p,
                           sans(attendu) if JUGE.rejeu else attendu, vu, comparer)
            else:
                comparer(p, attendu, vu)
    comparer(f'{nom} : état', [masque_etat(paire[0], h) for h in er], [masque_etat(paire[1], h) for h in ec])
    # Ordre entre la boucle principale et la lecture des événements : par chemin ; les nouveaux essais
    # d'une même requête (reculs tirés au hasard) ne comptent qu'une fois.
    tri = lambda l: sorted({json.dumps(e, sort_keys=True, ensure_ascii=False) for e in l})
    comparer(f'{nom} : échanges', tri(masque_echanges(paire[0], xr)), tri(masque_echanges(paire[1], xc)))
    if os.environ.get('BANC_VERBEUX'):
        print(f'{nom} : ' + ', '.join(f'{k} ×{len(v)}' for k, v in sorted(paire[0].faux.recu.items())))
    if coupe_apres:
        # Hub coupé puis relancé : aucune des deux Stations ne réutilise une connexion morte, et la
        # coupure a bien eu lieu avant la fin (sinon le scénario ne prouve rien).
        for st in paire:
            comparer(f'{nom} : coupure faite, aucune connexion morte réutilisée ({st.dir[-1]})', (1, 0),
                     (st.faux.generation, len(st.faux.recu.get('<connexion morte réutilisée>', []))))
    for cle in sorted(set(paire[0].faux.recu) | set(paire[1].faux.recu)):
        if cle == '<tls refusé>':
            # nombre de poignées refusées : hasard des reculs ; une poignée coupée par l'arrêt (SIGTERM)
            # compte aussi : seul le scénario à l'autorité étrangère est jugé
            if nom == 'autre-ac':
                comparer(f'{nom} : poignée TLS refusée', '<tls refusé>' in paire[0].faux.recu,
                         '<tls refusé>' in paire[1].faux.recu)
            continue
        a = [masque_requete(paire[0], x) for x in sans_machine(cle, paire[0].faux.recu.get(cle, []))]
        b = [masque_requete(paire[1], x) for x in sans_machine(cle, paire[1].faux.recu.get(cle, []))]
        comparer(f'{nom} : nombre reçu par {cle}', len(a), len(b))
        for k, (x, y) in enumerate(zip(a, b)):
            # écart voulu de l'agent HTTP (au rejeu figé : jugé contre le relevé du Rust de la référence)
            p = f'{nom} : {cle} n° {k}'
            tel = deplace and cle == '/api/v1/station/telemetry'

            def ramener(r, c, cmp, p=p, tel=tel):
                c = agent_http(p, r, c, cmp)
                return (telemetrie_deplace(p, r, c, cmp) if tel else r), c
            if tel:
                JUGE.declarer('écart voulu', 'verdict de position du hub')
            JUGE.ecart('agent HTTP', ramener, p, x, y, comparer)
    for f in ('hub-events.json',):
        lu = []
        for s in paire:
            p = os.path.join(s.dir, f)
            lu.append(open(p, 'rb').read() if os.path.exists(p) else None)
        if lu == [None, None]:
            comparer(f'{nom} : {f}', None, None)
            continue
        JUGE.ecart('événements gardés', lambda r, c, cmp: (avec_evenements(r, ec[0]['events']), c), f'{nom} : {f}',
                   lu[0], lu[1], comparer)



AGENT_RUST, AGENT_C = b'user-agent: RtkcStation/0.1.0', b'user-agent: RTKCStation/0.1.0'


def agent_http(nom, x, y, cmp=None):
    """Écart voulu du programme unique (décision du 17/12/2026 : tout renommer) : l'agent HTTP des
    requêtes vers le hub est « RTKCStation/0.1.0 » en C, « RtkcStation/0.1.0 » dans le Rust.
    x, y : (en-tête, corps) masqués. Seulement si l'en-tête du Rust porte l'ancien agent ; vérifié
    (Rust : une ligne de l'ancien agent, aucune du nouveau ; C : une du nouveau, aucune de l'ancien),
    puis l'agent du C est ramené à celui du Rust ; tout le reste est comparé octet pour octet."""
    cmp = cmp or comparer
    lr, lc = x[0].split(b'\r\n'), y[0].split(b'\r\n')
    if AGENT_RUST not in lr:
        return y
    cmp(f'{nom} : agent HTTP (Rust, ancien ; C, nouveau)', (1, 0, 1, 0),
        (lr.count(AGENT_RUST), lr.count(AGENT_C), lc.count(AGENT_C), lc.count(AGENT_RUST)))
    return (b'\r\n'.join(AGENT_RUST if l == AGENT_C else l for l in lc),) + tuple(y[1:])


def essai_agent_http():
    """L'outil de l'écart de l'agent : un vrai couple ramené à l'égalité ; contre-épreuves en écart :
    C avec l'ancien agent, C sans agent, C qui change un autre en-tête, C avec deux agents."""
    def req(*l):
        return (b'\r\n'.join((b'GET /api/v1/meta HTTP/1.1', b'accept: application/json') + l + (b'host: h',)), b'')
    r = req(AGENT_RUST)
    cas = [('vrai couple', req(AGENT_C), True), ('C avec l\'ancien agent', r, False), ('C sans agent', req(), False),
           ('C qui change un autre en-tête', (req(AGENT_C)[0].replace(b'host: h', b'host: i'), b''), False),
           ('C avec deux agents', req(AGENT_C, AGENT_C), False)]
    for nom, c, attendu in cas:
        vus = []
        y = agent_http('essai', r, c, lambda _n, a, b: vus.append(a == b))
        with JUGE.auto_essai('agent_http'):
            comparer(f'essai agent_http : {nom}', attendu, all(vus) and bool(vus) and y == r)


CONSTAT_HUB = {'agent': 'position', 'chain': None, 'class': 'position.hub_moved', 'level': 'critical',
               'text': 'le contrôle de position du hub conclut à une antenne déplacée'}
CLE_HUB = 'diag.position_hub'
ETATS = {'critical': 'alert', 'warning': 'watch'}


def sans_constat_deplace(nom, r, c, cmp=None):
    """Écart voulu (commit 4d3cdd0) : le verdict « moved » du hub est dit par les avis du hub, qui
    vérifient l'âge et les mesures ; le moteur des agents du C n'en fait plus ni constat ni diagnostic.
    r, c : /api/agents. Vérifié : le constat exact, un diagnostic et un événement levé dans le Rust,
    aucune trace dans le C ; ils sont retirés du relevé du Rust, le nombre et l'état de l'agent
    position et du coordinateur sont recalculés sur ce qui reste ; tout le reste est comparé tel quel."""
    cmp = cmp or comparer
    r = json.loads(json.dumps(r))
    diag = [d for d in r['diagnoses'] if d['key'] == CLE_HUB]
    evs = [e for e in r['events'] if e['key'] == CLE_HUB]
    trace = json.dumps(c, ensure_ascii=False)
    cmp(f'{nom} : verdict de position du hub (Rust, constat et diagnostic ; C, rien)',
        (1, [('critical', ['position'], ['[position] ' + CONSTAT_HUB['text']])], ['raised'], 0, 0),
        (r['findings'].count(CONSTAT_HUB), [(d['level'], d['agents'], d['evidence']) for d in diag],
         [e['event'] for e in evs], trace.count('position.hub_moved'), trace.count(CLE_HUB)))
    r['findings'] = [f for f in r['findings'] if f != CONSTAT_HUB]
    r['diagnoses'] = [d for d in r['diagnoses'] if d['key'] != CLE_HUB]
    r['events'] = [e for e in r['events'] if e['key'] != CLE_HUB]
    for a in r['agents']:
        if a['id'] not in ('position', 'coordinateur'):
            continue
        reste = [f['level'] for f in r['findings'] if f['agent'] == a['id']] if a['id'] == 'position' else \
                [d['level'] for d in r['diagnoses']]
        a['findings'] = len(reste)
        a['state'] = next((ETATS[n] for n in ('critical', 'warning') if n in reste), 'info' if reste else 'ok')
    return r


def telemetrie_deplace(nom, r, c, cmp=None):
    """Le même écart dans le résumé des agents de la télémétrie : r, c = (en-tête, corps) masqués."""
    cmp = cmp or comparer
    v = json.loads(r[1])
    d = v['agents']['diagnoses']
    cmp(f'{nom} : verdict de position du hub (Rust, un diagnostic ; C, aucun)', ([('critical', ['position'])], 0),
        ([(x['level'], x['agents']) for x in d if x['class'] == CLE_HUB], c[1].count(CLE_HUB.encode())))
    v['agents']['diagnoses'] = [x for x in d if x['class'] != CLE_HUB]
    return r[0], json.dumps(v, sort_keys=True, ensure_ascii=False).encode()


def avec_evenements(r, evs):
    """Écart voulu (commit 4d3cdd0) : le C garde les derniers événements avec le curseur, pour les avis
    du hub après un redémarrage. r : fichier du Rust ; rend le fichier attendu du C, octet pour octet :
    le même, avec les événements de /api/status (comparés à ceux du Rust dans l'état) à la fin."""
    if r is None:
        return None
    return r[:-1] + b',"events":' + json.dumps(evs, ensure_ascii=False, separators=(',', ':')).encode() + b'}'


def essai_deplace():
    """Contre-épreuves de sans_constat_deplace et telemetrie_deplace sur des valeurs fabriquées."""
    horl = {'agent': 'materiel', 'chain': None, 'class': 'materiel.clock', 'level': 'warning', 'text': 'h'}

    def releve_de(hub, niveau='critical'):
        d = [{'key': CLE_HUB, 'level': niveau, 'agents': ['position'],
              'evidence': ['[position] ' + CONSTAT_HUB['text']]}] if hub else []
        return {'agents': [{'id': 'position', 'findings': int(hub), 'state': 'alert' if hub else 'ok'},
                           {'id': 'coordinateur', 'findings': 1 + int(hub), 'state': 'alert' if hub else 'watch'}],
                'findings': [horl] + ([CONSTAT_HUB] if hub else []),
                'diagnoses': d + [{'key': 'diag.clock', 'level': 'warning', 'agents': ['materiel'], 'evidence': []}],
                'events': ([{'key': CLE_HUB, 'event': 'raised'}] if hub else []) + [{'key': 'diag.clock', 'event': 'raised'}]}

    def ecart(f, r, c):
        vus = []
        return f('essai', r, c, lambda _n, a, b: vus.append(a != b)) != c or any(vus)
    autre = releve_de(False)
    autre['agents'][1]['state'] = 'alert'
    moins = releve_de(False)
    moins['findings'] = []

    def tel(*classes):
        return b'POST', json.dumps({'agents': {'diagnoses': [{'class': k, 'level': n, 'agents': [a]} for k, n, a in classes]}},
                                   sort_keys=True).encode()
    hub, clock = (CLE_HUB, 'critical', 'position'), ('diag.clock', 'warning', 'materiel')
    with JUGE.auto_essai('verdict de position du hub'):
        comparer('essai verdict : vrai couple ; C qui garde le constat, autre état, autre constat perdu, Rust sans '
                 'constat, Rust à un autre niveau', (False,) + (True,) * 5,
                 tuple(ecart(sans_constat_deplace, r, c) for r, c in (
                     (releve_de(True), releve_de(False)), (releve_de(True), releve_de(True)), (releve_de(True), autre),
                     (releve_de(True), moins), (releve_de(False), releve_de(False)),
                     (releve_de(True, 'warning'), releve_de(False)))))
        comparer('essai verdict, télémétrie : vrai couple ; C qui le garde, C qui perd aussi un autre, Rust sans lui',
                 (False, True, True, True),
                 tuple(ecart(telemetrie_deplace, r, c) for r, c in (
                     (tel(hub, clock), tel(clock)), (tel(hub, clock), tel(hub, clock)), (tel(hub, clock), tel()),
                     (tel(clock), tel(clock)))))


def essai_evenements():
    """Contre-épreuves de avec_evenements : ancien fichier, événement manquant, autre curseur."""
    r, evs = b'{"hub_instance_id":"h","after":2}', [{'seq': 1, 'type': 'é'}, {'seq': 2, 'type': 'x'}]
    bon = '{"hub_instance_id":"h","after":2,"events":[{"seq":1,"type":"é"},{"seq":2,"type":"x"}]}'.encode()
    with JUGE.auto_essai('événements gardés'):
        comparer('essai événements gardés : vrai ; ancien fichier, un manquant, autre curseur',
                 (True, False, False, False),
                 tuple(avec_evenements(r, evs) == c for c in (
                     bon, r, bon.replace(b'{"seq":2,"type":"x"}', b'').replace(b',]', b']'),
                     bon.replace(b'"after":2', b'"after":3'))))


def essai_port_entier():
    """Le port d'essai n'est remplacé que s'il est un nombre entier à lui seul : jamais un morceau
    d'un nombre plus long (port 44073 tiré dans la CI de #315, au milieu de 18446744073709551615 dans
    la réponse « sortie … inconnue » de la Station C : faux écart)."""
    class Faux:
        ports = ['44073']
    comparer('masquer : port 44073 dans 18446744073709551615', b'sortie 18446744073709551615 inconnue, 127.0.0.1:<port>', Station.masquer(Faux(), b'sortie 18446744073709551615 inconnue, 127.0.0.1:44073'))


def main():
    essai_port_entier()
    essai_agent_http()
    essai_deplace()
    essai_evenements()
    os.makedirs(RACINE)
    try:
        pki()
        # 1. Liaison complète en HTTP sur la boucle locale : meta, cadences, antenne, télémétrie,
        # événements (resynchronisation), rapports.
        scenario('normal', '''url = "http://127.0.0.1:{h}"
token_file = "secrets/hub"
telemetry = true
update = false
''', NORMAL, 10)
        # 1 bis. Agents : résumé dans la télémétrie (`agents::telemetry_summary`) et relevé de la
        # liaison (`collect` : reliée, contexte du réseau lu comme FleetContext, verdict de position).
        agents = dict(NORMAL)
        agents['/api/v1/station/status'] = [jrep(200, dict(STATUS, features=['agents', 'fleet_context']))]
        agents['/api/v1/station/position-check'] = [jrep(200, {'verdict': 'moved', 'delta_m': 0.31})]
        agents['/api/v1/station/fleet-context'] = [jrep(200, {
            'reporting': 5, 'ignoré': [1], 'events': [
                {'family': 'position.hub', 'count': 2, 'total': 5, 'label': 'Déplacement', 'includes_you': True},
                {'family': 'flux.caster', 'count': 3, 'total': 5, 'cause': 'caster', 'since_utc': None}]})]
        scenario('agents', '''url = "http://127.0.0.1:{h}"
token_file = "secrets/hub"
telemetry = true
update = false
reports = false
''', agents, 8, agents=True, attendu=(True, True, True), deplace=True)
        for nom, corps in (('agents-flotte-fausse', {'reporting': 5, 'events': [{'family': 'f', 'count': 1.5,
                                                                                    'total': 2}]}),
                           ('agents-flotte-indisponible', {'unavailable': True, 'reporting': 5})):
            agents['/api/v1/station/fleet-context'] = [jrep(200, corps)]
            agents['/api/v1/station/position-check'] = [jrep(200, {'verdict': 'ok'})]
            scenario(nom, '''url = "http://127.0.0.1:{h}"
token_file = "secrets/hub"
telemetry = true
update = false
reports = false
events = false
''', agents, 8, agents=True, attendu=(True, False, False))
        # 2. HTTPS vérifié par l'AC du hub.
        scenario('tls', '''url = "https://127.0.0.1:{h}"
ca_file = "{ac}"
token_file = "secrets/hub"
update = false
events = false
reports = false
''', NORMAL, 3, tls=True)
        # 3. Certificat signé par une autre AC : refus, sans jeton envoyé.
        scenario('autre-ac', '''url = "https://127.0.0.1:{h}"
ca_file = "{autre}"
token_file = "secrets/hub"
update = false
reports = false
''', NORMAL, 3, tls=True)  # 3 : après la 2e, le nouvel essai suivant (2 s) pouvait tomber avant le relevé
        # 3 bis. Hub coupé puis relancé entre deux requêtes (connexions gardées ouvertes par le hub) :
        # la requête suivante part sur une connexion neuve, en HTTP comme en HTTPS.
        scenario('hub-coupe', '''url = "http://127.0.0.1:{h}"
token_file = "secrets/hub"
update = false
events = false
reports = false
''', NORMAL, 5, coupe_apres=2)
        scenario('hub-coupe-tls', '''url = "https://127.0.0.1:{h}"
ca_file = "{ac}"
token_file = "secrets/hub"
update = false
events = false
reports = false
''', NORMAL, 5, tls=True, coupe_apres=2)
        # 4. Jeton refusé (401), événements refusés.
        scenario('refus', '''url = "http://127.0.0.1:{h}"
token_file = "secrets/hub"
update = false
reports = false
''', {'/api/v1/meta': [jrep(401, {'code': 'token_invalid', 'error': 'jeton refusé st1.banc.secret'})],
      'events': [jrep(403, {'code': 'scope_missing', 'error': 'portée absente', 'retryable': False})]}, 1)
        # 5. Erreurs du hub : 503 avec Retry-After, JSON invalide, réponse trop grande, corps non
        # JSON, événements expirés (resynchronisation).
        scenario('erreurs', '''url = "http://127.0.0.1:{h}"
token_file = "secrets/hub"
update = false
reports = false
metadata = false
''', {'/api/v1/meta': [jrep(503, {'code': 'busy', 'error': 'occupé', 'retry_after_s': 3}), jrep(200, b'{pas du json'),
                       jrep(200, META)],
      '/api/v1/station/status': [jrep(500, b'<html>panne</html>', b'retry-after: 4\r\n'), jrep(200, STATUS)],
      '/api/v1/station/generations': [b'HTTP/1.1 200 OK\r\ncontent-length: 5000000\r\nconnection: close\r\n\r\n{}'],
      'events': [jrep(410, {'code': 'events_expired', 'error': 'trop ancien', 'hub_instance_id': 'hub-banc',
                            'oldest_available_seq': 5, 'last_seq': 9}),
                 jrep(200, {'hub_instance_id': 'hub-banc', 'oldest_available_seq': 5, 'last_seq': 9, 'next_after': 9,
                            'events': [{'seq': k, 'type': 'x'} for k in range(5, 10)]}), 'attente']}, 6)
        # 6. Jeton illisible et jeton mal formé : la liaison s'arrête en erreur.
        scenario('jeton-absent', '''url = "http://127.0.0.1:{h}"
token_file = "secrets/absent"
''', NORMAL, 0, attente=3)
        scenario('jeton-forme', '''url = "http://127.0.0.1:{h}"
token_file = "secrets/mauvais"
''', NORMAL, 0, fichiers={'secrets/mauvais': 'st1.sans-secret\n'}, attente=3)
        COMPTE['ecarts'] += JUGE.fin(COMPTE['ecarts'])
        print(f"banc hub : {COMPTE['comparaisons']} comparaisons, {COMPTE['ecarts']} écarts")
    finally:
        shutil.rmtree(RACINE, ignore_errors=True)
    sys.exit(1 if COMPTE['ecarts'] else 0)


if __name__ == '__main__':
    RUST, CBIN = sys.argv[1], sys.argv[2]
    PREFIXE = sys.argv[3:]
    JUGE = charger_gel().juge('hub', globals())
    main()

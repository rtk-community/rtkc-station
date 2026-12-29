"""Banc du point 5 de la tranche 2 : mise à jour du firmware du récepteur sur ordre du hub
(receiver_job.rs, contrat 18). L'exécutable Rust et l'exécutable C, chacun avec son faux hub et son
faux récepteur scripté sur 127.0.0.1 (mêmes scripts que banc/majour.py et banc/firmware.py),
reçoivent la même configuration et le même ordre signé (clé Ed25519 tirée pour le banc).

Un scénario est fait d'une ou deux vies de la station : la première lit l'ordre, télécharge et
vérifie le fichier, écrit la tâche et s'arrête (code 77) ; la seconde exécute la tâche avant
d'ouvrir ses entrées (`run_pending`), puis rapporte le résultat au hub et l'archive. Sont comparés
à chaque vie : le code de sortie, l'état `receiver_update` de `/api/status`, les requêtes reçues
par le faux hub (rapports, téléchargements), l'arbre `receiver/` (contenus compris), le journal
`firmware.jsonl` et les octets reçus par le faux récepteur. Masqués (forme vérifiée) : dates,
UUID, ports, dossier de la station. Chaque vie dure sa fenêtre ; sous un préfixe (valgrind), celle
de la Station C se prolonge (borne PROLONGATION) jusqu'à ce que son relevé soit celui de la Station
Rust : ralenti, le C n'a parfois pas encore interrogé le hub à la fin de la fenêtre.

À lancer dans un espace de noms réseau sans sortie (station-miseenroute/banc/sans-reseau).
Usage : python3 -I banc/rxjob.py <rtkc-station Rust> <rtkc-station C> [préfixe C…]"""
import base64
import hashlib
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
    """Définitions d'un autre banc (sans lancer son `main`)."""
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
FauxHub, rep, requete, port_libre, canonique = M['FauxHub'], M['rep'], M['requete'], M['port_libre'], M['canonique']
CLE, PUB, AUTRE = M['CLE'], M['PUB'], M['AUTRE']
Sept, Uni, Faux = F['Sept'], F['Uni'], F['Faux']

RACINE = f'/tmp/essai-0/smj-rx-{os.getpid():07d}'
COMPTE = {'comparaisons': 0, 'ecarts': 0}
# Borne haute de la prolongation d'une vie de la Station C sous un préfixe (valgrind), en secondes :
# large, pour une machine chargée ; atteinte seulement si le relevé du C reste différent (écart).
PROLONGATION = 300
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
# Coupure au milieu de l'envoi : bien plus que ce que la liaison garde en attente (tampon d'émission TCP :
# 4 Mio au plus), pour que la Station ne puisse jamais avoir tout remis à la liaison avant la coupure.
GROS = bytes(range(256)) * 65536  # 16 Mio
PKG = bytes(ENTETE) + bytes((i * 13) % 251 for i in range(3000))
RX = '/api/v1/station/receiver-update'


def t(d):
    return time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime(time.time() + d))


def ordre(fichier, brand='septentrio', product='mosaic-X5', version='4.15.0', nom='mosaic-x5-4.15.0.suf', cle=CLE,
          debut=-3600, fin=3600, ident=7, sha=None, taille=None, alterer=None):
    m = {'kind': 'receiver_firmware', 'brand': brand, 'product': product, 'version': version, 'file_name': nom,
         'size': taille or len(fichier), 'sha256': sha or hashlib.sha256(fichier).hexdigest()}
    sig = 'ed25519:' + base64.b64encode(cle.sign(canonique(m))).decode()
    f = dict(m, url=f'{RX}/{ident}/file', manifest=m, signature=sig)
    del f['kind']
    if alterer:
        alterer(f)
    return {'receiver_update_id': ident, 'state': 'planned', 'not_before_utc': t(debut), 'not_after_utc': t(fin),
            'firmware': f}


BASE = '''[station]
name = "Banc récepteur"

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
update = false
receiver_updates = true
receiver_target = "tcp:127.0.0.1:{rx}"
{cle}
'''

DATE = re.compile(r'\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(\.\d+)?Z')
UUID = re.compile(r'[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}')
LONGUEUR = re.compile(r'content-length: \d+')


def masquer(s, subs):
    if isinstance(s, (bytes, bytearray)):
        s = bytes(s).decode('utf-8', 'replace')
    for a, b in subs:
        if a.isdigit():
            # port entier seulement, jamais un morceau d'un nombre plus long (garde des chiffres des deux côtés)
            # ni d'un mot (empreinte SHA-256 en hexadécimal du journal : « …c28380b… », faux écart vu)
            s = re.sub(r'(?<![0-9A-Za-z_])(?<![0-9]\.)' + a + r'(?![0-9A-Za-z_])(?!\.[0-9])', b, s)
        else:
            s = s.replace(a, b)
    s = UUID.sub('<uuid>', s)
    s = DATE.sub('<date>', s)
    return LONGUEUR.sub('content-length: <n>', s)


def arbre(racine, subs):
    out = []
    for d, sous, fichiers in os.walk(racine):
        for n in sorted(sous + fichiers):
            p = os.path.join(d, n)
            rel = os.path.relpath(p, racine)
            if os.path.islink(p):
                out.append(f'l {rel} {os.readlink(p)}')
            elif os.path.isdir(p):
                out.append(f'd {rel} {os.stat(p).st_mode & 0o7777:o}')
            else:
                b = open(p, 'rb').read()
                c = b.decode('utf-8', 'replace') if n.endswith('.json') or n == '.job.lock' else \
                    hashlib.sha256(b).hexdigest()[:16]
                out.append(f'f {rel} {os.stat(p).st_mode & 0o7777:o} {c}')
    return sorted(masquer(x, subs) for x in out)


class Station:
    def __init__(self, nom, binaire, prefixe, hub, rx, cle, fichiers):
        self.nom = nom[:-2]  # scénario, sans la place (« -r », « -c »)
        self.dir = os.path.join(RACINE, nom)
        self.binaire = binaire
        self.prefixe = prefixe
        os.makedirs(os.path.join(self.dir, 'secrets'), mode=0o700)
        self.port = port_libre()
        self.hub = hub
        self.rx = rx
        with open(os.path.join(self.dir, 'station.toml'), 'w') as f:
            f.write(BASE.format(port=self.port, h=hub.port, rx=rx.port, cle=cle))
        for chemin, contenu in dict({'secrets/hub': 'st1.banc.secret\n'}, **fichiers).items():
            p = os.path.join(self.dir, chemin)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, 'wb') as f:
                f.write(contenu if isinstance(contenu, bytes) else contenu.replace('@DIR', self.dir).encode())
            os.chmod(p, 0o600)
        self.subs = [(self.dir, '<dir>'), (str(hub.port), '<hub>'), (str(rx.port), '<rx>'), (str(self.port), '<port>')]
        self.vu = 0

    def recus(self):
        """Requêtes reçues par le faux hub depuis le début de la vie (masquées)."""
        recu = []
        for k, b in list(self.hub.recu[self.vu:]):
            # Nouveaux essais identiques et consécutifs (téléchargement repris toutes les 5, 10, 15 s)
            # comptés en un : leur nombre au moment du relevé dépend de la vitesse (valgrind).
            if RX in k and (not recu or recu[-1] != (k, masquer(b, self.subs)) or not k.endswith('/file')):
                recu.append((k, masquer(b, self.subs)))
        return recu

    def releve(self, etat):
        """Ce qui est comparé d'une vie, hors code de sortie."""
        rdir = os.path.join(self.dir, 'receiver')
        j = os.path.join(self.dir, 'firmware.jsonl')
        return {'etat': masquer(json.dumps(etat, ensure_ascii=False, sort_keys=True), self.subs),
                'recu': self.recus(),
                'receiver': arbre(rdir, self.subs) if os.path.lexists(rdir) else None,
                'journal': masquer(open(j, 'rb').read(), self.subs) if os.path.exists(j) else None,
                'recepteur': F['releve'](self.rx.rec),  # « T@ » répétés comptés en un
                'fichier_recu': getattr(self.rx.servi, 'fichier_recu', None)}  # octets du fichier arrivés (coupure)

    def vie(self, duree, attendu=None):
        """Une vie de la station : jusqu'à sa sortie ou `duree` secondes ; relevé. Si `attendu` est
        donné (fonction rendant le relevé de la Station Rust pour cette vie, ou None tant qu'elle
        n'a pas fini), la vie se prolonge au-delà des `duree` secondes, PROLONGATION secondes au
        plus, jusqu'à ce que le relevé soit celui de la Station Rust (événement attendu)."""
        env = dict(os.environ)
        env['RUST_LOG'] = 'warn'
        env['STATION_BASE_DIR'] = self.dir
        log = open(os.path.join(self.dir, 'station.log'), 'a')
        with M['LANCEMENT']:
            proc = subprocess.Popen(self.prefixe + [self.binaire, '--config', os.path.join(self.dir, 'station.toml')],
                                    env=env, stdout=log, stderr=log, cwd=self.dir)
        # L'horloge du relevé part quand l'API répond (sous valgrind, le démarrage du C est lent ;
        # `run_pending` passe avant l'API dans les deux programmes).
        prete = time.time() + 120
        while time.time() < prete and proc.poll() is None:
            try:
                socket.create_connection(('127.0.0.1', self.port), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        fin = time.time() + duree
        borne = fin + (PROLONGATION if attendu else 0)
        etat = None
        while time.time() < fin and proc.poll() is None:
            try:
                etat = requete(self.port, '/api/status')['hubs'][0]['receiver_update']
            except (OSError, ValueError, KeyError, IndexError, TypeError):
                pass
            time.sleep(0.5)
        # Prolongation : la fenêtre est passée, le relevé n'est pas (encore) celui du Rust.
        arrive = False
        while proc.poll() is None and time.time() < borne:
            try:
                etat = requete(self.port, '/api/status')['hubs'][0]['receiver_update']
            except (OSError, ValueError, KeyError, IndexError, TypeError):
                pass
            r = attendu()
            try:
                if r is not None and sans_nombre(self.releve(etat), self.nom) == synchro(r, self.nom):
                    arrive = True
                    break
            except OSError:  # fichier de receiver/ renommé pendant la lecture : relevé suivant
                pass
            time.sleep(0.5)
        if time.time() > fin + 1:
            with VERROU:
                print(f'  {os.path.basename(self.dir)} : relevé prolongé de {time.time() - fin:.0f} s '
                      f'({"relevé du Rust atteint" if arrive else "sans atteindre le relevé du Rust"})')
        code = proc.poll()
        if code is None:
            if not arrive:
                try:
                    etat = requete(self.port, '/api/status')['hubs'][0]['receiver_update']
                except (OSError, ValueError, KeyError, IndexError, TypeError):
                    etat = 'muet'
            proc.send_signal(signal.SIGTERM)
            try:
                proc.wait(timeout=30)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
        log.close()
        out = self.releve(etat)
        self.vu = len(self.hub.recu)
        out['code'] = code if code is not None else 'tué'
        return out


def synchro(r, nom):
    """Relevé de la Station Rust tel que la Station C doit l'atteindre pour arrêter la prolongation
    de sa vie : sans le code de sortie, et avec l'écart voulu de l'agent HTTP déjà ramené (requêtes
    du Rust récrites avec l'agent du C, comme à la comparaison finale de `scenario`). Sans cette
    récriture, aucun relevé du C ne pouvait égaler celui du Rust dès qu'une requête partait vers le
    faux hub : la prolongation allait toujours jusqu'à PROLONGATION (300 s) et le C, laissé en vie
    bien après l'instant du relevé du Rust, passait à l'état suivant (téléchargement abandonné,
    interrogation suivante du hub) : faux écarts sous valgrind (attente, trop-long, inventaire).
    De même pour la coupure pendant l'envoi (scénarios sept-coupure et sept-coupure-milieu).
    Ce n'est qu'un critère d'arrêt : la comparaison finale vérifie toujours ces écarts eux-mêmes."""
    out = {k: v for k, v in r.items() if k != 'code'}
    out['recu'] = agent_http('synchro', r['recu'], [], lambda *_: None)
    out = sans_nombre(out, nom)
    if nom in (COUPURE, MILIEU):
        for champ in COUPURE_CHAMPS:
            out[champ] = coupure('synchro', out[champ], None, r['fichier_recu'] if nom == COUPURE else '<n>',
                                 lambda *_: None)
    return out


def scenario(nom, vies, scripts=None, fabrique=None, cle=None, fichiers=None, classe=None):
    """vies : [(durée, scripts de la vie ou None)] ; fabrique : faux récepteur (ou None)."""
    cle = f'update_signing_key = "{PUB}"' if cle is None else cle
    res = [None, None]
    # Relevé de la Station Rust à la fin de chacune de ses vies. Sous un préfixe (valgrind), la vie
    # de la Station C se prolonge au-delà de sa fenêtre tant que son relevé n'est pas celui-là :
    # ralentie, elle n'a parfois pas encore interrogé le faux hub ni traité sa réponse quand la
    # fenêtre se ferme. Sans préfixe, fenêtre fixe comme avant. La comparaison reste entière.
    rust = [None] * len(vies)

    def un(k, qui, binaire, prefixe):
        hub = FauxHub(scripts or {})
        rx = Faux(fabrique or (lambda: Sept({}, b'')))
        s = (classe or Station)(f'{nom}-{qui}', binaire, prefixe, hub, rx, cle, fichiers or {})
        out = []
        for v, (duree, sc) in enumerate(vies):
            if sc:
                for kk, x in sc.items():
                    hub.scripts[kk] = list(x)
            if k == 0:
                try:
                    out.append(s.vie(duree))
                finally:
                    rust[v] = out[v] if len(out) > v else {}
            else:
                out.append(s.vie(duree, (lambda v=v: rust[v]) if prefixe else None))
            time.sleep(0.3)
        rx.stop()
        res[k] = out

    fils = [threading.Thread(target=un, args=(0, 'r', RUST, [])),
            threading.Thread(target=un, args=(1, 'c', CBIN, PREFIXE))]
    for f in fils:
        f.start()
    for f in fils:
        f.join()
    for v, (a, b) in enumerate(zip(res[0], res[1])):
        if nom == MILIEU and not JUGE.geler:
            # nombre d'octets annoncé par la Station C (aux deux places au rejeu), puis nommé « <n> »
            with JUGE.controles("coupure pendant l'envoi"):
                for place, x in (('Rust', a), ('C', b)) if JUGE.rejeu else (('C', b),):
                    au_milieu(f'{nom} (vie {v + 1}), place {place}', x, len(GROS), comparer)
            a, b = sans_nombre(a, nom), sans_nombre(b, nom)
        for champ in ('code', 'etat', 'recu', 'receiver', 'journal', 'recepteur'):
            coupe = nom in (COUPURE, MILIEU) and champ in COUPURE_CHAMPS

            def ramener(r, c, cmp, qui=f'{nom} (vie {v + 1})', champ=champ, coupe=coupe,
                        n=b['fichier_recu'] if nom == COUPURE else '<n>'):
                if champ == 'recu':
                    r = agent_http(qui, r, c, cmp)
                if coupe:
                    r = coupure(f'{qui} : {champ}', r, c, n, cmp)
                return r, c

            if coupe:
                JUGE.declarer('écart voulu', "coupure pendant l'envoi")
            if champ == 'recu' or coupe:
                # écarts voulus (au rejeu figé : jugés contre le relevé du Rust de la référence)
                JUGE.ecart('agent HTTP' if champ == 'recu' else "coupure pendant l'envoi", ramener,
                           f'{nom} (vie {v + 1}) : {champ}', a[champ], b[champ], comparer)
            else:
                comparer(f'{nom} (vie {v + 1}) : {champ}', a[champ], b[champ])
    with VERROU:
        print(f'  {nom} : ' + ' ; '.join(f'vie {v + 1} code {a["code"]}, {json.loads(a["etat"]).get("state") if a["etat"].startswith("{") else a["etat"]}'
                                       for v, a in enumerate(res[0])))


OK = [rep(202, {'accepted': True})]
RIEN = {RX: [rep(200, {'receiver_update_id': None})]}


def resultat(ident, pipeline='base', state='installed'):
    return json.dumps({'receiver_update_id': ident, 'pipeline': pipeline, 'state': state, 'before_version': '4.14.10.1',
                       'after_version': '4.15.0', 'reason': 'fait', 'at_utc': '2026-11-20T10:00:00Z'}, indent=2)


def job(fichier, ident=7, brand='septentrio', product='mosaic-X5', version='4.15.0', nom='mosaic-x5-4.15.0.suf',
        fin=3600, cible='tcp:127.0.0.1:@RX'):
    """Tâche déjà écrite (vie unique) : preuve signée, fichier à côté."""
    o = ordre(fichier, brand, product, version, nom, ident=ident, fin=fin)
    f = o['firmware']
    return {'receiver_update_id': ident, 'pipeline': 'base', 'brand': brand, 'product': product, 'version': version,
            'file': f'@DIR/receiver/{ident}-{nom}', 'file_name': nom, 'sha256': f['sha256'], 'size': f['size'],
            'target': cible, 'baud': 115200, 'not_after_utc': o['not_after_utc'], 'created_at_utc': t(-60),
            'proof': {'hub_url': 'http://127.0.0.1:@HUB', 'not_before_utc': o['not_before_utc'],
                      'manifest': f['manifest'], 'signature': f['signature']}}



def essai_port_entier():
    """Le port d'essai n'est remplacé que s'il est un nombre entier à lui seul : jamais un morceau
    d'un nombre plus long (port 44073 tiré dans la CI de #315, au milieu de 18446744073709551615 dans
    la réponse « sortie … inconnue » de la Station C : faux écart)."""
    comparer('masquer : port 44073 dans 18446744073709551615', 'sortie 18446744073709551615 inconnue, 127.0.0.1:<port>', masquer('sortie 18446744073709551615 inconnue, 127.0.0.1:44073', [('/tmp/sd-x', '<dir>'), ('44073', '<port>')]))
    # ni dans une empreinte hexadécimale (port 28380 tiré au milieu de « …8c28380b8… » du journal) ;
    # auto-essai sans Station, jugé en direct (hors de la référence figée, plus ancienne)
    with JUGE.auto_essai('masquer_hexa'):
        comparer('masquer : port 28380 dans une empreinte SHA-256', '"sha256":"f969dfad9215ca9e81ed57a98c28380b8052aca65df0a0c4b2b84042727c60d5","device":"tcp:127.0.0.1:<rx>"',
                 masquer('"sha256":"f969dfad9215ca9e81ed57a98c28380b8052aca65df0a0c4b2b84042727c60d5","device":"tcp:127.0.0.1:28380"', [('28380', '<rx>')]))


AGENT_RUST, AGENT_C = '\r\nuser-agent: RtkcStation/0.1.0\r\n', '\r\nuser-agent: RTKCStation/0.1.0\r\n'


def agent_http(nom, r, c, cmp=None):
    """Écart voulu du programme unique (décision du 17/12/2026 : tout renommer) : l'agent HTTP des
    requêtes au hub est « RTKCStation/0.1.0 » en C, « RtkcStation/0.1.0 » dans le Rust. r, c :
    listes (chemin, requête) reçues par le faux hub. Vérifié (Rust : ancien agent exact, jamais le
    nouveau ; C : nouveau exact, jamais l'ancien ; autant de fois), puis les requêtes du Rust sont
    récrites avec l'agent du C ; tout le reste est comparé tel quel."""
    cmp = cmp or comparer
    compte = lambda v, t: sum(x[1].count(t) for x in v if isinstance(x, tuple) and isinstance(x[1], str))
    n = compte(r, AGENT_RUST)
    if not n:
        return r
    cmp(f'{nom} : agent HTTP (Rust ancien, C nouveau, autant de fois)', (n, 0, n, 0),
        (n, compte(r, AGENT_C), compte(c, AGENT_C), compte(c, AGENT_RUST)))
    return [(x[0], x[1].replace(AGENT_RUST, AGENT_C)) + tuple(x[2:]) if isinstance(x, tuple) and isinstance(x[1], str) else x
            for x in r]


def essai_agent_http():
    """Vrai couple ramené à l'égalité ; contre-épreuves en écart : C avec l'ancien agent, C sans agent,
    C qui change autre chose."""
    def req(a, x=''):
        return [('/u', 'GET /u HTTP/1.1' + a + 'host: h\r\n\r\n' + x)]
    r = req(AGENT_RUST)

    def essai(c):
        vus = []
        return any(vus) if agent_http('essai', r, c, lambda _n, a, b: vus.append(a != b)) == c else True
    with JUGE.auto_essai('agent_http'):
        comparer('essai agent_http (récepteur) : vrai couple ; ancien agent, sans agent, autre chose', (False, True, True, True),
                 (essai(req(AGENT_C)), essai(r), essai(req('\r\n')), essai(req(AGENT_C, '!'))))


COUPURE, COUPURE_CHAMPS = 'sept-coupure', ('etat', 'recu', 'receiver')
COUPURE_CAUSE = 'Connection reset by peer (os error 104)'
# Même coupure, mais vraiment au milieu du fichier (GROS) : le nombre d'octets annoncé change d'un
# passage à l'autre ; il est jugé par ses bornes (`au_milieu`), puis nommé « <n> ».
MILIEU = 'sept-coupure-milieu'
ANNONCE = re.compile(r'après au moins (\d+) octets')


def textes(v):
    """Tous les textes d'un relevé."""
    return [v] if isinstance(v, str) else [t for x in v for t in textes(x)] if isinstance(v, (list, tuple)) else []


def phrases(n):
    """Raison rapportée à la coupure : par le Rust, par le C (`n` octets)."""
    return (f"liaison avec le récepteur : {COUPURE_CAUSE} ; rien n'a été envoyé",
            f'mise à jour interrompue après au moins {n} octets ({COUPURE_CAUSE}), vérifier le récepteur')


def compte_coupure(v, n):
    """(phrase du Rust, état refused, phrase du C avec `n` octets, état failed) : nombre de fois."""
    t = '\n'.join(textes(v))
    dit_r, dit_c = phrases(n)
    return (t.count(dit_r), len(re.findall('"state": ?"refused"', t)), t.count(dit_c),
            len(re.findall('"state": ?"failed"', t)))


def sans_nombre(releve, nom):
    """Scénario sept-coupure-milieu : nombre annoncé remplacé par « <n> », octets lus par le faux récepteur
    ôtés (l'un et l'autre dépendent du passage). Autres scénarios : relevé rendu tel quel."""
    if nom != MILIEU:
        return releve

    def f(v):
        if isinstance(v, str):
            return ANNONCE.sub('après au moins <n> octets', v)
        return type(v)(f(x) for x in v) if isinstance(v, (list, tuple)) else v
    return dict({k: f(v) for k, v in releve.items()}, fichier_recu=None)


def au_milieu(nom, releve, taille, cmp):
    """Relevé d'une Station C coupée au milieu de l'envoi : la même phrase (nombre, cause) et l'état failed
    une fois dans l'état, le rapport au hub et le résultat gardé, jamais la phrase ni l'état du Rust ;
    octets lus par le faux récepteur <= nombre annoncé < taille du fichier."""
    lus = releve['fichier_recu']
    vus = ANNONCE.findall('\n'.join(textes(releve['etat'])))
    n = int(vus[0]) if vus else -1
    cmp(f'{nom} : coupure au milieu (lus {lus}, annoncés {n}, fichier {taille})',
        (True, True, [(0, 0, 1, 1)] * len(COUPURE_CHAMPS)),
        (lus is not None and 1000 <= lus <= n, n < taille, [compte_coupure(releve[c], n) for c in COUPURE_CHAMPS]))


def coupure(nom, r, c, n, cmp=None):
    """Écart voulu des scénarios sept-coupure et sept-coupure-milieu : la liaison tombe pendant l'envoi du fichier. Le Rust
    dit « rien n'a été envoyé », état refused ; le C dit que la mise à jour est interrompue après au
    moins `n` octets, avec la cause, et demande de vérifier le récepteur, état failed. `n` : octets du
    fichier que le faux récepteur a vraiment reçus (sept-coupure), ou « <n> » une fois le nombre jugé par
    `au_milieu` (sept-coupure-milieu). Vérifié (chaque phrase et chaque état une fois, à
    sa place seulement), puis le relevé du Rust est récrit avec ceux du C ; le reste est comparé tel
    quel."""
    cmp = cmp or comparer
    dit_r, dit_c = phrases(n)

    def recrire(v):
        if isinstance(v, str):
            return re.sub('("state": ?)"refused"', r'\1"failed"', v.replace(dit_r, dit_c))
        return type(v)(recrire(x) for x in v) if isinstance(v, (list, tuple)) else v

    cmp(f'{nom} : coupure (Rust « rien envoyé », refused ; C interrompue après {n} octets, failed)',
        ((1, 1, 0, 0), (0, 0, 1, 1)), (compte_coupure(r, n), compte_coupure(c, n)))
    return recrire(r)


def essai_coupure():
    """Vrai couple ramené à l'égalité ; contre-épreuves en écart : C qui dit encore « rien envoyé »,
    autre nombre d'octets, autre cause, autre état, autre champ changé, Rust qui dit déjà le texte du C."""
    def etat(raison, state, x=''):
        return json.dumps({'reason': raison, 'state': state, 'x': x}, ensure_ascii=False)
    ancien, neuf = phrases(5000)
    r, bon = etat(ancien, 'refused'), etat(neuf, 'failed')

    def essai(r, c, n=5000):
        vus = []
        return coupure('essai', r, c, n, lambda _n, a, b: vus.append(a != b)) != c or any(vus)
    with JUGE.auto_essai('coupure'):
        comparer("essai coupure : vrai couple ; ancien texte, octets, cause, état, autre champ, Rust nouveau",
                 (False,) + (True,) * 7,
                 (essai(r, bon), essai(r, r), essai(r, bon, 1000), essai(r, bon.replace('5000', '4096')),
                  essai(r, bon.replace('reset by peer', 'refused')), essai(r, etat(neuf, 'refused')),
                  essai(r, etat(neuf, 'failed', '!')), essai(bon, bon)))

        def milieu(n=8192, lus=4096, rapport=None, raison=None, state='failed'):
            e = etat(raison or phrases(n)[1], state)
            vus = []
            au_milieu('essai', {'etat': e, 'recu': [('/r', rapport or e)], 'receiver': [e], 'fichier_recu': lus}, 9000,
                      lambda _n, a, b: vus.append(a != b))
            return any(vus)
        comparer("essai au_milieu : vrai relevé, tout ce qui est lu ; fichier entier annoncé, moins que lu, rien lu, "
                 "autre nombre au hub, ancien texte, autre cause, autre état", (False, False) + (True,) * 7,
                 (milieu(), milieu(4096), milieu(9000), milieu(4095), milieu(lus=None), milieu(rapport=etat(phrases(8191)[1], 'failed')),
                  milieu(raison=ancien), milieu(raison=phrases(8192)[1].replace('reset by peer', 'refused')),
                  milieu(state='refused')))


def main():
    M['compter_fils_perdus'](COMPTE, VERROU)
    essai_port_entier()
    essai_agent_http()
    essai_coupure()
    # banc figé (tools/banc_gel.py) : la preuve du hub dans job.json est signée par le faux hub sur
    # ses dates (heure du passage) ; sa signature change donc à chaque passage
    JUGE.masque_motif(r'"signature": "ed25519:[A-Za-z0-9+/]+=*"', '"signature": "ed25519:<signature du passage>"')
    os.makedirs(RACINE)
    F7 = f'{RX}/7/file'
    R7 = f'POST {RX}/7/report'
    sept = lambda: Sept({'new_firmware': '4.15.0'}, SUF)
    uni = lambda: Uni({'new_firmware': 'R4.10Build20739'}, PKG)
    s = [
        # Cycle complet : ordre, téléchargement, tâche, arrêt 77, exécution au redémarrage, rapport.
        ('sept-cycle', [(40, None), (60, RIEN)], {RX: [rep(200, ordre(SUF))], F7: [rep(200, SUF, brut=True)], R7: OK},
         sept, None, None),
        ('unicore-cycle', [(40, None), (90, RIEN)],
         {RX: [rep(200, ordre(PKG, 'unicore', 'UM980', 'R4.10Build20739', 'UM980_R4.10Build20739.pkg'))],
          F7: [rep(200, PKG, brut=True)], R7: OK}, uni, None, None),
        # Ordre refusé avant tout téléchargement.
        ('signature', [(25, None)], {RX: [rep(200, ordre(SUF, cle=AUTRE))], R7: OK}, None, None, None),
        ('marque', [(25, None)], {RX: [rep(200, ordre(SUF, brand='ublox'))], R7: OK}, None, None, None),
        ('champ', [(25, None)], {RX: [rep(200, ordre(SUF, alterer=lambda f: f.update(size=1)))], R7: OK}, None, None,
         None),
        ('plus-tard', [(25, None)], {RX: [rep(200, ordre(SUF, debut=3600, fin=7200))]}, None, None, None),
        ('passe', [(25, None)], {RX: [rep(200, ordre(SUF, debut=-7200, fin=-3600))]}, None, None, None),
        ('sans-cle', [(25, None)], {RX: [rep(200, ordre(SUF))]}, None, '', None),
        ('hors-tunnel', [(25, None)], {RX: [rep(403, {'code': 'vpn_required', 'error': 'tunnel exigé'})]}, None, None,
         None),
        ('rien', [(25, None)], RIEN, None, None, None),
        ('deja-lance', [(25, None)], {RX: [rep(200, dict(ordre(SUF), state='running'))]}, None, None, None),
        # Téléchargement.
        ('empreinte', [(25, None)], {RX: [rep(200, ordre(SUF, sha='0' * 64))], F7: [rep(200, SUF, brut=True)], R7: OK},
         None, None, None),
        ('trop-long', [(30, None)], {RX: [rep(200, ordre(SUF))], F7: [rep(200, SUF + b'x', brut=True)], R7: OK}, None,
         None, None),
        ('absent', [(85, None)], {RX: [rep(200, ordre(SUF))], F7: [rep(404, {'code': 'not_found', 'error': 'x'})],
                                  R7: OK}, None, None, None),
        ('rapport-refuse', [(40, None)], {RX: [rep(200, ordre(SUF, cle=AUTRE))],
                                          R7: [rep(500, {'code': 'x', 'error': 'panne', 'retryable': True}),
                                               rep(500, {'code': 'x', 'error': 'panne', 'retryable': True}),
                                               rep(202, {})]}, None, None, None),
        # Tâche déjà là, ou dossier en travers.
        ('attente', [(30, None)], {RX: [rep(200, ordre(SUF))]}, None, None,
         {'receiver/job.json': b'{}', 'receiver/.job.lock': b''}),
        ('stockage', [(15, None)], {RX: [rep(200, ordre(SUF))]}, None, None, {'receiver': b'fichier'}),
        ('deja-fait', [(25, None)], {RX: [rep(200, ordre(SUF))]}, None, None,
         {'receiver/history/result-7.json': resultat(7)}),
        # Résultats en attente au démarrage.
        ('resultat', [(20, RIEN)], {R7: OK}, None, None, {'receiver/result-7.json': resultat(7)}),
        ('resultat-404', [(20, RIEN)], {R7: [rep(404, {'code': 'not_found', 'error': 'x'})]}, None, None,
         {'receiver/result-7.json': resultat(7), 'receiver/result-8.json': resultat(8, 'autre')}),
        ('resultat-refuse', [(20, RIEN)], {R7: [rep(400, {'code': 'bad', 'error': 'non'})]}, None, None,
         {'receiver/result-7.json': resultat(7)}),
        ('resultat-reessai', [(45, RIEN)], {R7: [rep(503, {'code': 'x', 'error': 'p', 'retryable': True})] * 3 + OK},
         None, None, {'receiver/result-7.json': resultat(7, state='failed')}),
        ('inventaire', [(15, RIEN)], {R7: OK}, None, None,
         {'receiver/result-7.json': resultat(7), 'receiver/copie': resultat(7)}),
        # Exécution au démarrage (tâche écrite à la main).
        ('interrompue', [(20, RIEN)], {R7: OK}, None, None,
         {'receiver/job.running.json': '@JOB', 'receiver/7-mosaic-x5-4.15.0.suf': SUF}),
        ('fenetre-passee', [(20, RIEN)], {R7: OK}, None, None,
         {'receiver/job.json': '@JOBPASSE', 'receiver/7-mosaic-x5-4.15.0.suf': SUF}),
        ('fichier-altere', [(20, RIEN)], {R7: OK}, None, None,
         {'receiver/job.json': '@JOB', 'receiver/7-mosaic-x5-4.15.0.suf': SUF[:-1] + b'x'}),
        ('recepteur-absent', [(20, RIEN)], {R7: OK}, None, None,
         {'receiver/job.json': '@JOBFERME', 'receiver/7-mosaic-x5-4.15.0.suf': SUF}),
        ('tache-illisible', [(20, RIEN)], {R7: OK}, None, None, {'receiver/job.json': '{"receiver_update_id":"x"}'}),
        ('sept-tache', [(45, RIEN)], {R7: OK}, sept, None,
         {'receiver/job.json': '@JOB', 'receiver/7-mosaic-x5-4.15.0.suf': SUF}),
        # Coupure franche pendant l'envoi : le fichier est arrivé, le récepteur en a lu 1 000 octets. Le
        # Rust rapporte « refused … rien n'a été envoyé » (défaut) ; le C dit ce qui est parti (`coupure`).
        ('sept-coupure', [(30, RIEN)], {R7: OK}, lambda: Sept({'upgrade': 'closemid', 'jusquau_bout': True}, SUF), None,
         {'receiver/job.json': '@JOB', 'receiver/7-mosaic-x5-4.15.0.suf': SUF}),
    ]
    fils = []
    for nom, vies, scripts, fab, cle, fichiers in s:
        fils.append(threading.Thread(target=lancer, args=(nom, vies, scripts, fab, cle, fichiers)))
    for f in fils:
        f.start()
    for f in fils:
        f.join()
    # Coupure franche au milieu de l'envoi : le récepteur lit au moins 1 000 octets d'un fichier de 16 Mio et
    # coupe sans attendre la suite. Le C doit annoncer au moins ce qui a été lu et moins que le fichier.
    # Après les autres : partie pas encore dans la référence figée, jugée en direct au rejeu.
    JUGE.hors_reference(MILIEU, lancer, MILIEU, [(30, RIEN)], {R7: OK}, lambda: Sept({'upgrade': 'closemid'}, GROS), None,
                        {'receiver/job.json': '@JOB', 'receiver/7-mosaic-x5-4.15.0.suf': GROS}, GROS)
    COMPTE['ecarts'] += JUGE.fin(COMPTE['ecarts'])
    print(f'banc récepteur (receiver_job) : {COMPTE["comparaisons"]} comparaisons, {COMPTE["ecarts"]} écarts')
    if COMPTE['ecarts'] == 0:
        shutil.rmtree(RACINE, ignore_errors=True)
    sys.exit(1 if COMPTE['ecarts'] else 0)


def lancer(nom, vies, scripts, fab, cle, fichiers, contenu=SUF):
    """Tâches écrites à la main : `@JOB…` rempli par station (dossier, ports du faux hub et du faux
    récepteur connus une fois ceux-ci ouverts), pour le fichier `contenu`."""
    if fichiers and any(isinstance(v, str) and v.startswith('@JOB') for v in fichiers.values()):
        modeles = {k: v for k, v in fichiers.items() if isinstance(v, str) and v.startswith('@JOB')}
        base = {k: v for k, v in fichiers.items() if k not in modeles}

        class Patch(Station):
            def __init__(self, nom_, binaire, prefixe, hub, rx, cle_, fich):
                f = dict(fich)
                for k, v in modeles.items():
                    j = job(contenu, fin=-1800 if v == '@JOBPASSE' else 3600,
                            cible='tcp:127.0.0.1:1' if v == '@JOBFERME' else f'tcp:127.0.0.1:{rx.port}')
                    f[k] = json.dumps(j, indent=2).replace('@HUB', str(hub.port))
                super().__init__(nom_, binaire, prefixe, hub, rx, cle_, f)

        return scenario(nom, vies, scripts, fab, cle, base, Patch)
    return scenario(nom, vies, scripts, fab, cle, fichiers)

JUGE = charger_gel().juge('majour-rxjob', globals())
main()

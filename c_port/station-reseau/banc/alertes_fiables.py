# SPDX-License-Identifier: AGPL-3.0-or-later
"""Une alerte arrive-t-elle toujours, une seule fois ? La vraie Station C, un faux récepteur, de faux
canaux (webhook, ntfy, courriel), tout sur 127.0.0.1. Propre au C : le Rust perd ces alertes (écart voulu,
include/station/st_alertes.h).

  adresses     le message d’échec conserve la cause, sans les adresses de destination ;
  silence      deuxième panne pendant le silence entre deux envois : reçue à la fin du silence ;
  reseau       webhook injoignable quand la panne commence : reçue une fois à son retour, sans doublon sur
               le canal qui marchait ;
  redemarrage  panne non remise avant l'arrêt : reçue après ; panne toujours là : pas redite ; panne
               disparue pendant l'arrêt : dite résolue (3 min, pas avec --court) ;
  arret        arrêt pendant un envoi (webhook muet) : le canal déjà servi ne reçoit pas la panne deux fois ;
  refus        webhook qui prend le message et répond 500 : pas une copie toutes les dix secondes ;
  motdepasse   réinitialisation du mot de passe juste après une rafale d'échecs : les deux alertes.

Usage : python3 -I banc/alertes_fiables.py [--court | --adresses] <rtkc-station C>. Code 0 si tout est conforme."""
import http.client
import json
import os
import quopri
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time

COURT = '--court' in sys.argv
CBIN = [a for a in sys.argv[1:] if not a.startswith('--')][0]
RACINE = tempfile.mkdtemp(prefix='alertes-fiables-')
T0 = time.time()
VERROU = threading.Lock()
COMPTE = {'controles': 0, 'echecs': 0}


def controle(nom, ok, detail=''):
    with VERROU:
        COMPTE['controles'] += 1
        COMPTE['echecs'] += not ok
        print(f'{time.time() - T0:6.1f} s  {"ok   " if ok else "ÉCHEC"} {nom}' + (f' : {detail}' if not ok else ''),
              flush=True)


PORTS = set()


def reserver():
    """Une prise liée à un port jamais donné dans ce banc (les scénarios tournent ensemble)."""
    while True:
        s = socket.socket()
        s.bind(('127.0.0.1', 0))
        p = s.getsockname()[1]
        with VERROU:
            if p not in PORTS:
                PORTS.add(p)
                return s
        s.close()


def ecoute():
    s = reserver()
    s.listen(16)
    return s


def port_libre():
    s = reserver()
    p = s.getsockname()[1]
    s.close()
    return p


def trame(t, n):
    b = bytes([0xd3, 0, n, t >> 4, (t & 15) << 4]) + bytes(n - 2)
    c = 0
    for o in b:
        c ^= o << 16
        for _ in range(8):
            c <<= 1
            if c & 0x1000000:
                c ^= 0x1864CFB
    return b + c.to_bytes(3, 'big')


class Recepteur:
    """Envoie des trames tant que parle est vrai ; muet, il garde la connexion."""

    def __init__(self):
        self.parle = True
        self.l = ecoute()
        self.port = self.l.getsockname()[1]
        threading.Thread(target=self.boucle, daemon=True).start()

    def boucle(self):
        while True:
            c, _ = self.l.accept()
            threading.Thread(target=self.client, args=(c,), daemon=True).start()

    def client(self, c):
        try:
            while True:
                if self.parle:
                    c.sendall(trame(1230, 10) + trame(1077, 60))
                time.sleep(1)
        except OSError:
            pass


class Canal:
    """Faux webhook ou ntfy : liste des messages reçus (événement, clé, message) ou (corps). `statut` :
    réponse donnée après avoir pris le message, None pour ne jamais répondre."""

    def __init__(self, ouvert=True, statut='200 OK', echo=False):
        self.echo = echo
        self.l, self.recu, self.statut = reserver(), [], statut  # liée sans écouter : connexion refusée
        self.port = self.l.getsockname()[1]
        if ouvert:
            self.ouvrir()

    def ouvrir(self):
        self.l.listen(16)
        threading.Thread(target=self.boucle, daemon=True).start()

    def boucle(self):
        while True:
            c, _ = self.l.accept()
            with c:
                c.settimeout(10)
                d = b''
                try:
                    while True:
                        tete, sep, corps = d.partition(b'\r\n\r\n')
                        m = re.search(rb'(?i)content-length: (\d+)', tete)
                        if sep and m and len(corps) >= int(m.group(1)):
                            break
                        x = c.recv(65536)
                        if not x:
                            break
                        d += x
                    try:
                        j = json.loads(corps)
                        self.recu.append((j['event'], j['key'], j['message']))
                    except ValueError:
                        self.recu.append(('ntfy', '', corps.decode()))
                    if self.statut is None:
                        c.settimeout(60)
                        c.recv(1)  # jusqu'à ce que la Station raccroche
                        continue
                    reponse = tete.split(b' ')[1] if self.echo else b''
                    c.sendall(f'HTTP/1.1 {self.statut}\r\ncontent-length: {len(reponse)}\r\nconnection: close\r\n\r\n'.encode() + reponse)
                except OSError:
                    pass

    def de(self, cle):
        return [r[0] for r in self.recu if r[1] == cle]


class Smtp:
    def __init__(self):
        self.recu = []
        self.l = ecoute()
        self.port = self.l.getsockname()[1]
        threading.Thread(target=self.boucle, daemon=True).start()

    def boucle(self):
        while True:
            c, _ = self.l.accept()
            with c:
                c.settimeout(10)
                f, data, corps = c.makefile('rb'), False, b''
                try:
                    c.sendall(b'220 essai\r\n')
                    for l in f:
                        if data and l != b'.\r\n':
                            corps += l
                            continue
                        if data:
                            data = False
                            self.recu.append(quopri.decodestring(corps).decode(errors='replace'))
                            c.sendall(b'250 ok\r\n')
                        elif l[:4].upper() == b'DATA':
                            data, corps = True, b''
                            c.sendall(b'354 ok\r\n')
                        elif l[:4].upper() == b'QUIT':
                            c.sendall(b'221 ok\r\n')
                            break
                        else:
                            c.sendall(b'250 ok\r\n')
                except OSError:
                    pass


STATIONS = []


class Station:
    def __init__(self, nom, rx, notify):
        self.dir = os.path.join(RACINE, nom)
        os.makedirs(self.dir, mode=0o700)
        self.port = port_libre()
        with open(os.path.join(self.dir, 'station.toml'), 'w') as f:
            f.write(f'''[station]
name = "Essai"
[api]
listen = "127.0.0.1:{self.port}"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{rx.port}"
[notify]
{notify}
''')
        self.demarrer()

    def demarrer(self):
        env = {k: v for k, v in os.environ.items() if not k.lower().endswith('_proxy')}
        with open(os.path.join(self.dir, 'journal'), 'a') as log:
            self.p = subprocess.Popen([CBIN, '--config', os.path.join(self.dir, 'station.toml')], cwd=self.dir, env=env,
                                      stdout=log, stderr=log)
        STATIONS.append(self.p)
        fin = time.time() + 60
        while time.time() < fin and self.p.poll() is None:
            try:
                socket.create_connection(('127.0.0.1', self.port), timeout=1).close()
                return
            except OSError:
                time.sleep(0.2)
        with open(os.path.join(self.dir, 'journal')) as f:
            raise RuntimeError('Station absente : ' + f.read()[-1500:])

    def arreter(self):
        self.p.send_signal(signal.SIGTERM)
        try:
            code = self.p.wait(30)
        except subprocess.TimeoutExpired:
            self.p.kill()
            code = 'arrêt forcé'
        controle(f'{os.path.basename(self.dir)} : arrêt propre', code == 0, str(code))

    def requete(self, methode, chemin, corps=None, cookie=None, source='127.0.0.1'):
        c = http.client.HTTPConnection('127.0.0.1', self.port, timeout=30, source_address=(source, 0))
        h = {'content-type': 'application/json', 'origin': f'http://127.0.0.1:{self.port}'}
        if cookie:
            h['cookie'] = cookie
        c.request(methode, chemin, None if corps is None else json.dumps(corps), h)
        r = c.getresponse()
        return r.status, r.getheader('set-cookie') or '', r.read()


def attendre(cond, delai):
    fin = time.time() + delai
    while time.time() < fin:
        if cond():
            return True
        time.sleep(0.5)
    return cond()


ENTREE = 'input:base'


def adresses():
    def etat():
        st, _, b = s.requete('GET', '/api/settings')
        if st != 200:
            raise RuntimeError(f'lecture des réglages refusée ({st})')
        return json.loads(b)['notify']

    # Deux ports réservés mais sans écoute. Les deux adresses sont configurées
    # et doivent rester dans les réglages, jamais dans les erreurs ni le journal.
    with reserver() as n, reserver() as w:
        ntfy = f'http://127.0.0.1:{n.getsockname()[1]}/sujet-prive'
        webhook = f'http://127.0.0.1:{w.getsockname()[1]}/appel?cle=lien-prive'
        s = Station('adresses', Recepteur(), f'ntfy = "{ntfy}"\nwebhook = "{webhook}"\nmin_level = "critical"')
        try:
            st, _, _ = s.requete('POST', '/api/notify/test', {})
            controle('adresses, essai accepté', st == 202, st)

            controle('adresses, échec des deux envois', attendre(lambda: etat()['failed'] == 1, 15))
            v = etat()
            controle('adresses, destinations conservées dans les réglages',
                     v['channels']['ntfy_masked'] and v['channels']['webhook_masked'] and
                     all(x in open(os.path.join(s.dir, 'station.toml'), encoding='utf-8').read() for x in (ntfy, webhook)))
            controle('adresses, masquées sans session', ntfy not in json.dumps(v) and webhook not in json.dumps(v))
            cause = 'error sending request: client error (Connect): tcp connect error: Connection refused (os error 111)'
            erreurs = [f'{canal}: {cause}' for canal in ('ntfy', 'webhook')]
            controle('adresses, cause exacte dans le dernier échec', v['last_error'] == ' ; '.join(erreurs))
        finally:
            s.arreter()
        with open(os.path.join(s.dir, 'notifications.jsonl'), encoding='utf-8') as journal:
            tests = [e for e in map(json.loads, journal) if e['event'] == 'test']
        controle('adresses, causes exactes dans le journal', len(tests) == 1 and tests[0]['errors'] == erreurs)
        for nom in ('notifications.jsonl', 'journal'):
            with open(os.path.join(s.dir, nom), encoding='utf-8', errors='replace') as journal:
                texte = journal.read()
            controle(f'adresses absentes de {nom}', 'sujet-prive' not in texte and 'lien-prive' not in texte)

    # Un service en panne peut répéter l’adresse entière dans le corps HTTP.
    w, n = Canal(statut='404 Not Found', echo=True), Canal(statut='500 Error', echo=True)
    s = Station('echo', Recepteur(), f'webhook = "http://127.0.0.1:{w.port}/appel-prive?cle=temoin"\n'
                f'ntfy = "http://127.0.0.1:{n.port}/canal-prive"\nmin_level = "critical"')
    try:
        statut, _, _ = s.requete('POST', '/api/notify/test', {})
        controle('écho, essai accepté', statut == 202)
        controle('écho, deux réponses reçues', attendre(lambda: etat()['failed'] == 1, 15) and len(w.recu) == len(n.recu) == 1)
        erreurs = ['ntfy : HTTP 500', 'webhook : HTTP 404']
        controle('écho, canal et statut seuls', etat()['last_error'] == ' ; '.join(erreurs))
    finally:
        s.arreter()
    with open(os.path.join(s.dir, 'notifications.jsonl'), encoding='utf-8') as journal:
        tests = [e for e in map(json.loads, journal) if e['event'] == 'test']
    controle('écho, statuts exacts dans le journal', len(tests) == 1 and tests[0]['errors'] == erreurs)
    for nom in ('notifications.jsonl', 'journal'):
        with open(os.path.join(s.dir, nom), encoding='utf-8', errors='replace') as journal:
            texte = journal.read()
        controle(f'écho absent de {nom}', all(x not in texte for x in ('canal-prive', 'appel-prive', 'cle=temoin')))


def silence():
    rx, w = Recepteur(), Canal()
    s = Station('silence', rx, f'webhook = "http://127.0.0.1:{w.port}/x"\nquiet_s = 100')
    time.sleep(33)
    rx.parle = False
    controle('silence : première panne reçue', attendre(lambda: w.de(ENTREE) == ['raised'], 60), str(w.recu))
    t = time.time()
    rx.parle = True
    controle('silence : fin reçue', attendre(lambda: w.de(ENTREE) == ['raised', 'resolved'], 30), str(w.recu))
    rx.parle = False
    controle('silence : deuxième panne reçue à la fin du silence',
             attendre(lambda: w.de(ENTREE) == ['raised', 'resolved', 'raised'], t + 125 - time.time()), str(w.recu))
    controle('silence : elle a attendu la fin du silence', time.time() - t > 95, f'{time.time() - t:.0f} s')
    s.arreter()


def reseau():
    rx, w, n = Recepteur(), Canal(ouvert=False), Canal()
    s = Station('reseau', rx, f'webhook = "http://127.0.0.1:{w.port}/x"\nntfy = "http://127.0.0.1:{n.port}/s"')
    time.sleep(33)
    rx.parle = False
    muet = lambda c: [r for r in c.recu if 'récepteur muet' in r[2]]
    controle('réseau : le canal qui marche reçoit la panne', attendre(lambda: len(muet(n)) == 1, 60), str(n.recu))
    time.sleep(15)
    w.ouvrir()
    controle('réseau : panne reçue au retour du canal', attendre(lambda: len(muet(w)) == 1, 200), str(w.recu))
    time.sleep(30)
    controle('réseau : une seule fois sur chaque canal', (len(muet(w)), len(muet(n))) == (1, 1), f'{w.recu} {n.recu}')
    s.arreter()


def redemarrage():
    rx, w = Recepteur(), Canal(ouvert=False)
    s = Station('redemarrage', rx, f'webhook = "http://127.0.0.1:{w.port}/x"')
    time.sleep(33)
    rx.parle = False

    def rate():
        with open(os.path.join(s.dir, 'journal')) as f:
            j = f.read()
        # Un envoi raté après la panne : le sien, ou celui d'une autre alerte de la machine (charge, horloge)
        # qui passe avant elle dans la file.
        return f'échec raised {ENTREE}' in j or '[alertes] échec ' in j.partition('récepteur muet depuis')[2]
    # 130 s : cette autre alerte double l'attente du canal (10, 20, 40, 80 s) avant l'essai suivant.
    controle('redémarrage : panne pas encore remise', attendre(rate, 130) and not w.recu, str(w.recu))
    s.arreter()
    w.ouvrir()
    rx.parle = True
    s.demarrer()
    controle('redémarrage : ce qui attendait est reçu', attendre(lambda: w.de(ENTREE) == ['raised'], 20), str(w.recu))
    rx.parle = False
    time.sleep(80)
    controle('redémarrage : panne toujours là, pas redite', w.de(ENTREE) == ['raised'], str(w.recu))
    if not COURT:
        s.arreter()
        rx.parle = True
        s.demarrer()
        controle('redémarrage : panne disparue pendant l\'arrêt, dite résolue',
                 attendre(lambda: w.de(ENTREE) == ['raised', 'resolved'], 200), str(w.recu))
    e = os.stat(os.path.join(s.dir, 'secrets/alertes.etat')).st_mode & 0o777
    controle('redémarrage : état lisible par la Station seule', e == 0o600, oct(e))
    s.arreter()


def arret():
    rx, w, n = Recepteur(), Canal(statut=None), Canal()
    s = Station('arret', rx, f'webhook = "http://127.0.0.1:{w.port}/x"\nntfy = "http://127.0.0.1:{n.port}/s"\n'
                'min_level = "critical"')
    time.sleep(33)
    rx.parle = False
    muet = lambda c: [r for r in c.recu if 'récepteur muet' in r[2]]
    controle('arrêt : panne prise par le webhook, sans réponse', attendre(lambda: len(muet(w)) == 1, 60), str(w.recu))
    for _ in range(2):
        s.arreter()
        s.demarrer()
        time.sleep(8)
    controle('arrêt : une seule fois sur chaque canal après deux redémarrages', (len(muet(w)), len(muet(n))) == (1, 1),
             f'{w.recu} {n.recu}')
    s.arreter()


def refus():
    rx, w = Recepteur(), Canal(statut='500 Internal Server Error')
    s = Station('refus', rx, f'webhook = "http://127.0.0.1:{w.port}/x"\nmin_level = "critical"')
    time.sleep(33)
    rx.parle = False
    controle('refus : panne prise par le webhook', attendre(lambda: w.de(ENTREE) == ['raised'], 60), str(w.recu))
    time.sleep(100)
    controle('refus : une seule copie de plus en 100 s', w.de(ENTREE) == ['raised', 'raised'], str(w.recu))
    s.arreter()


def motdepasse():
    rx, w, m = Recepteur(), Canal(), Smtp()
    s = Station('motdepasse', rx, f'webhook = "http://127.0.0.1:{w.port}/x"\nemail_to = "a@b.fr"\n'
                f'email_smtp = "smtp://127.0.0.1:{m.port}"\nemail_from = "s@b.fr"')
    st, _, _ = s.requete('POST', '/api/login/setup', {'password': 'motdepasse-long'})
    controle('mot de passe : adresse du webhook à retaper', st == 403, str(st))
    st, _, _ = s.requete('POST', '/api/login/setup', {'password': 'motdepasse-long', 'proof': f'http://127.0.0.1:{w.port}/x'})
    controle('mot de passe : choisi', st == 200, str(st))
    s.requete('POST', '/api/login/forgot', {})
    jeton = lambda: [x for x in (re.search(r'reinitialiser=([0-9a-f]+)', c) for c in m.recu) if x]
    controle('mot de passe : lien reçu', attendre(lambda: bool(jeton()), 20), str(m.recu))
    for _ in range(12):
        s.requete('POST', '/api/login', {'password': 'mauvais-mauvais'}, source='127.0.0.2')
    textes = lambda: ' | '.join(r[2] for r in w.recu)
    controle('mot de passe : rafale d\'échecs dite', attendre(lambda: 'Rafale' in textes(), 20), textes())
    st, _, b = s.requete('POST', '/api/login/reset', {'token': jeton()[0].group(1), 'password': 'nouveau-motdepasse'})
    controle('mot de passe : réinitialisé', st == 200, f'{st} {b[:200]}')
    controle('mot de passe : réinitialisation dite aussi', attendre(lambda: 'réinitialisé' in textes(), 20), textes())
    s.arreter()


def lancer(f):
    try:
        f()
    except Exception as e:
        controle(f.__name__, False, repr(e))


try:
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(1))
    cas = (adresses,) if '--adresses' in sys.argv else (silence, reseau, redemarrage, arret, refus, motdepasse, adresses)
    fils = [threading.Thread(target=lancer, args=(f,), daemon=True) for f in cas]
    for f in fils:
        f.start()
    for f in fils:
        f.join()
finally:
    # une Station dont le scénario s'est arrêté en route ne reste pas derrière le banc
    for p in STATIONS:
        if p.poll() is None:
            p.kill()
            p.wait()
    shutil.rmtree(RACINE, ignore_errors=True)
print(f"alertes fiables : {COMPTE['controles']} contrôles, {COMPTE['echecs']} échecs")
sys.exit(1 if COMPTE['echecs'] else 0)

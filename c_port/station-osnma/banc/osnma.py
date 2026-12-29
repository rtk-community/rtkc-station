"""Banc d'OSNMA en lecture seule (Station C) : lance l'exécutable de la Station sur 127.0.0.1, avec un
faux récepteur (un petit serveur TCP local) qui envoie, une fois par seconde, des trames FABRIQUÉES
(jeu inventé, voir osnma_flux.c : jamais de données réelles). Vérifie, par l'API :
  - désactivé par défaut : aucune chaîne lue, même avec un flux OSNMA ;
  - récepteur sans OSNMA (trames UBX et autres blocs SBF) : « non_disponible », sans alerte ni erreur ;
  - en service, usurpation, échec, initialisation : états, satellites, alertes (seulement si le
    réglage d'alerte est actif) ;
  - réglages : connexion exigée, type de contenu, valeurs refusées, enregistrement dans osnma.json,
    ligne au journal des états, effet immédiat (allumer puis éteindre pendant que le flux arrive) ;
  - alerte « non_authentifie » au bout du délai réglé, ligne au journal ;
  - blocage en option (désactivé par défaut) : la copie servie sur la sortie TCP perd les satellites Galileo
    refusés ou non authentifiés au-delà du délai (messages RTCM relus et leur CRC contrôlé), les autres
    messages et les trames non touchées restent identiques, levée automatique, journal, effet immédiat de
    l'interrupteur ;
  - aucune commande n'est envoyée au faux récepteur : ce qu'il reçoit est compté et doit rester vide.
Usage : python3 -I osnma.py <rtkc-station> <osnma_flux> [préfixe, p. ex. valgrind …]"""
import http.client
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time

BINAIRE, FLUX = sys.argv[1], sys.argv[2]
PREFIXE = sys.argv[3:]
LENT = 8.0 if PREFIXE else 1.0
RACINE = f'/tmp/essai-0/osnma-banc-{os.getpid()}'
COMPTE = {'ok': 0, 'ko': 0}

CONFIG = '''[station]
name = "Banc OSNMA"

[api]
listen = "127.0.0.1:{port}"

[[pipeline]]
id = "base"

[pipeline.station]
station_id = 1234
ecef = [4201000.5, 177000.25, 4779000.75]
antenna = "TRM59800.00     NONE"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{recepteur}"

[[pipeline.output]]
kind = "tcp_server"
listen = "127.0.0.1:{sortie}"
'''


def verifier(nom, obtenu, attendu):
    if obtenu == attendu:
        COMPTE['ok'] += 1
    else:
        COMPTE['ko'] += 1
        print(f'ÉCART {nom} : obtenu {obtenu!r}, attendu {attendu!r}')


def ports_libres(n):
    """n ports libres, tous différents. Les n prises restent ouvertes ensemble jusqu'à la fin du
    choix : le système ne peut donc pas rendre deux fois le même numéro. Pris l'un après l'autre,
    chacun relâché avant le suivant, deux services du banc pouvaient recevoir le même port ; le
    client web parlait alors au faux récepteur, qui envoie du binaire."""
    prises = []
    try:
        for _ in range(n):
            s = socket.socket()
            s.bind(('127.0.0.1', 0))
            prises.append(s)
        ports = [s.getsockname()[1] for s in prises]
    finally:
        for s in prises:
            s.close()
    if len(set(ports)) != n:
        raise SystemExit(f'ports du banc non distincts : {ports}')
    return ports


class FauxRecepteur:
    """Serveur TCP : à chaque connexion de la Station, envoie le fichier choisi une fois par seconde ;
    compte les octets que la Station lui envoie (il doit n'en recevoir aucun)."""

    def __init__(self, port):
        self.port = port
        self.fichier = None
        self.recu = 0
        self.arret = False
        self.srv = socket.socket()
        self.srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.srv.bind(('127.0.0.1', port))
        self.srv.listen(4)
        self.srv.settimeout(0.2)
        self.fil = threading.Thread(target=self.boucle, daemon=True)
        self.fil.start()

    def choisir(self, nom):
        with open(os.path.join(FLUX_DIR, nom), 'rb') as f:
            self.fichier = f.read()

    def boucle(self):
        while not self.arret:
            try:
                c, _ = self.srv.accept()
            except OSError:
                continue
            c.settimeout(0.05)
            prochain = 0.0
            try:
                while not self.arret:
                    try:
                        d = c.recv(4096)
                        if d == b'':
                            break
                        self.recu += len(d)
                    except socket.timeout:
                        pass
                    if time.time() >= prochain and self.fichier:
                        c.sendall(self.fichier)
                        prochain = time.time() + 1.0
            except OSError:
                pass
            finally:
                c.close()

    def fermer(self):
        self.arret = True
        self.fil.join(timeout=5)
        self.srv.close()


def requete(port, methode, chemin, corps=None, entetes=None):
    c = http.client.HTTPConnection('127.0.0.1', port, timeout=30)
    h = {'Host': f'127.0.0.1:{port}'}
    h.update(entetes or {})
    try:
        c.request(methode, chemin, body=corps, headers=h)
        r = c.getresponse()
        return r.status, r.read(), r.getheaders()
    finally:
        c.close()


def obtenir(port, chemin):
    st, b, _ = requete(port, 'GET', chemin)
    return st, (json.loads(b) if b[:1] in (b'{', b'[') else b)


def attendre(port, condition, delai):
    fin = time.time() + delai * LENT
    v = None
    while time.time() < fin:
        st, v = obtenir(port, '/api/osnma')
        if st == 200 and condition(v):
            return v
        time.sleep(0.3)
    return v


class Station:
    def __init__(self, nom, reglages=None, brut=None):
        self.dossier = os.path.join(RACINE, nom)
        os.makedirs(self.dossier)
        self.port, self.sortie, port_rx = ports_libres(3)
        self.rx = FauxRecepteur(port_rx)
        with open(os.path.join(self.dossier, 'station.toml'), 'w') as f:
            f.write(CONFIG.format(port=self.port, recepteur=self.rx.port, sortie=self.sortie))
        if reglages is not None:
            with open(os.path.join(self.dossier, 'osnma.json'), 'w') as f:
                json.dump(reglages, f)
        if brut is not None:
            with open(os.path.join(self.dossier, 'osnma.json'), 'w') as f:
                f.write(brut)
        env = dict(os.environ, STATION_CONFIG=os.path.join(self.dossier, 'station.toml'), RUST_LOG='warn')
        env.pop('STATION_ALLOWED_HOSTS', None)
        # Les visiteurs du banc, sur 127.0.0.1, tiennent lieu d'appareils du réseau local.
        env['STATION_LOCAL_NETWORKS'] = '127.0.0.0/8'
        self.log = open(os.path.join(RACINE, nom + '.log'), 'w')
        self.proc = subprocess.Popen(PREFIXE + [BINAIRE, '--config', env['STATION_CONFIG']], env=env, stdout=self.log,
                                     stderr=self.log, cwd=self.dossier)
        fin = time.time() + 60 * LENT
        while time.time() < fin:
            try:
                socket.create_connection(('127.0.0.1', self.port), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
            if self.proc.poll() is not None:
                break
        else:
            raise SystemExit('la Station ne répond pas')
        if self.proc.poll() is not None:
            self.log.close()
            print(open(self.log.name, errors='replace').read()[-3000:])
            raise SystemExit(f'la Station s\'est arrêtée (code {self.proc.poll()})')
        self.cookie = None

    def connexion(self):
        o = {'Origin': f'http://127.0.0.1:{self.port}', 'Content-Type': 'application/json'}
        st, _, hs = requete(self.port, 'POST', '/api/login/setup', b'{"password":"motdepasse-long"}', o)
        verifier('création du mot de passe', st, 200)
        for k, v in hs:
            if k.lower() == 'set-cookie' and 'rtkc_session=' in v:
                self.cookie = v.split(';')[0]
        verifier('cookie de session reçu', bool(self.cookie), True)

    def entetes(self, json_type=True):
        h = {'Origin': f'http://127.0.0.1:{self.port}'}
        if json_type:
            h['Content-Type'] = 'application/json'
        if self.cookie:
            h['Cookie'] = self.cookie
        return h

    def regler(self, corps, connecte=True, json_type=True):
        h = self.entetes(json_type)
        if not connecte:
            h.pop('Cookie', None)
            h['Forwarded'] = 'for=127.0.0.1'
        return requete(self.port, 'POST', '/api/osnma/settings', corps, h)

    def journal(self):
        st, v = obtenir(self.port, '/api/journal/etats')
        return v['entries'] if st == 200 else []

    def arreter(self):
        self.proc.send_signal(signal.SIGTERM)
        try:
            self.proc.wait(timeout=30 * LENT)
        except subprocess.TimeoutExpired:
            self.proc.kill()
        self.log.close()
        self.rx.fermer()
        # La Station est un programme à interrompre : un arrêt par SIGTERM peut rendre 0 ou 143.
        return self.proc.returncode


def chaine(v):
    c = v['chains']
    return c[0] if c else None


def scenario_defaut():
    """Désactivé par défaut."""
    s = Station('defaut')
    try:
        s.rx.choisir('service.bin')
        time.sleep(3 * LENT)
        st, v = obtenir(s.port, '/api/osnma')
        verifier('défaut : route présente', st, 200)
        verifier('défaut : désactivé, aucune chaîne lue', (v['enabled'], v['chains']), (False, []))
        verifier('défaut : réglages éteints', v['settings'], {'actif': False, 'alerte': False, 'delai_s': 600, 'bloquer': False})
        st, v = obtenir(s.port, '/api/osnma/settings')
        verifier('défaut : réglages seuls', (st, v), (200, {'actif': False, 'alerte': False, 'delai_s': 600, 'bloquer': False}))
        verifier('défaut : aucun fichier osnma.json écrit', os.path.exists(os.path.join(s.dossier, 'osnma.json')), False)
        # --- réglages : refus
        st, _, _ = s.regler(b'{"actif":true}', connecte=False)
        verifier('réglage sans connexion', st, 401)
        s.connexion()
        st, _, _ = s.regler(b'{"actif":true}', json_type=False)
        verifier('réglage sans Content-Type', st, 415)
        for corps, nom in [(b'{"inconnu":1}', 'clé inconnue'), (b'{"actif":"oui"}', 'type faux'), (b'{"delai_s":5}', 'délai trop court'),
                           (b'{"delai_s":999999}', 'délai trop long'), (b'{"bloquer":"oui"}', 'blocage : type faux'), (b'[1]', 'tableau'), (b'{', 'JSON cassé')]:
            st, _, _ = s.regler(corps)
            verifier(f'réglage refusé : {nom}', st, 422)
        verifier('réglages refusés : rien d\'écrit', os.path.exists(os.path.join(s.dossier, 'osnma.json')), False)
        # --- allumer pendant que le flux arrive
        st, b, _ = s.regler(b'{"actif":true}')
        verifier('allumer : réglage accepté', (st, json.loads(b)), (200, {'actif': True, 'alerte': False, 'delai_s': 600, 'bloquer': False}))
        with open(os.path.join(s.dossier, 'osnma.json')) as f:
            verifier('allumer : fichier osnma.json écrit', json.load(f), {'actif': True, 'alerte': False, 'delai_s': 600, 'bloquer': False})
        v = attendre(s.port, lambda v: chaine(v) and chaine(v)['state'] == 'en_service', 20)
        c = chaine(v)
        verifier('allumé : en service', c and c['state'], 'en_service')
        verifier('allumé : satellites authentifiés', c and c['authenticated_sats'], ['E02', 'E05', 'E12'])
        verifier('allumé : aucun satellite refusé', c and c['spoofed_sats'], [])
        verifier('allumé : chaîne nommée', c and c['id'], 'base')
        verifier('allumé : alerte éteinte (réglage d\'alerte éteint)', c and c['alert'], {'active': False, 'reason': None})
        verifier('allumé : écart de l\'heure lu', c and abs(c['time_delta_s'] - 0.0021) < 1e-6, True)
        titres = [e['title'] for e in s.journal()]
        verifier('allumer : noté au journal des états', 'Lecture OSNMA : réglages changés' in titres, True)
        # --- éteindre : plus rien n'est lu, la chaîne disparaît de la réponse
        st, _, _ = s.regler(b'{"actif":false}')
        verifier('éteindre : accepté', st, 200)
        st, v = obtenir(s.port, '/api/osnma')
        verifier('éteint : aucune chaîne', (v['enabled'], v['chains']), (False, []))
        verifier('aucune commande envoyée au récepteur', s.rx.recu, 0)
    finally:
        s.arreter()


def scenario(nom, fichier, attendu_etat, sats=None, spoof=None, alerte=None, reglages=None, apres=None):
    s = Station(nom, reglages or {'actif': True, 'alerte': True})
    try:
        s.rx.choisir(fichier)
        if attendu_etat == 'non_disponible':
            time.sleep(4 * LENT)  # le flux arrive, rien d'OSNMA n'y est : l'état ne bouge pas
            st, v = obtenir(s.port, '/api/osnma')
        else:
            v = attendre(s.port, lambda v: chaine(v) and chaine(v)['state'] == attendu_etat, 20)
        c = chaine(v)
        verifier(f'{nom} : état', c and c['state'], attendu_etat)
        if sats is not None:
            verifier(f'{nom} : satellites authentifiés', c['authenticated_sats'], sats)
        if spoof is not None:
            verifier(f'{nom} : satellites refusés', c['spoofed_sats'], spoof)
        if attendu_etat == 'non_disponible':
            verifier(f'{nom} : aucune donnée, sans erreur', (c['code'], c['age_s'], c['authenticated_sats']), (None, None, None))
        verifier(f'{nom} : alerte', (c['alert']['active'], c['alert']['reason']), alerte)
        if apres:
            apres(s)
        verifier(f'{nom} : aucune commande envoyée au récepteur', s.rx.recu, 0)
    finally:
        s.arreter()


def apres_usurpation(s):
    # l'alerte est notée au journal des états au relevé suivant (10 s)
    fin = time.time() + 25 * LENT
    trouve = False
    while time.time() < fin and not trouve:
        trouve = any(e['title'] == 'Alerte OSNMA sur la chaîne base' for e in s.journal())
        time.sleep(0.5)
    verifier('usurpation : alerte notée au journal des états', trouve, True)


def apres_initialisation(s):
    v = attendre(s.port, lambda v: chaine(v) and chaine(v)['alert']['active'], 45)
    verifier('initialisation : alerte « non_authentifie » après le délai', chaine(v)['alert'],
             {'active': True, 'reason': 'non_authentifie'})



# ---- Blocage en option : lecture de la sortie TCP de la Station -------------------------------------------
def crc24q(data):
    crc = 0
    for b in data:
        crc ^= b << 16
        for _ in range(8):
            crc <<= 1
            if crc & 0x1000000:
                crc ^= 0x1864CFB
        crc &= 0xFFFFFF
    return crc


def trames_rtcm(donnees):
    """Trames RTCM entières (préambule, longueur, CRC contrôlé) de `donnees` : liste de (octets, type, satellites)."""
    sortie, i = [], 0
    while i + 6 <= len(donnees):
        if donnees[i] != 0xD3:
            i += 1
            continue
        n = ((donnees[i + 1] & 3) << 8) | donnees[i + 2]
        if i + n + 6 > len(donnees):
            break
        t = donnees[i:i + n + 6]
        if crc24q(t[:-3]) != int.from_bytes(t[-3:], 'big'):
            i += 1
            continue
        typ = (t[3] << 4) | (t[4] >> 4)
        sats = None
        if 1091 <= typ <= 1097:
            bits = int.from_bytes(t[3:3 + n], 'big')
            total = n * 8
            masque = (bits >> (total - 73 - 64)) & ((1 << 64) - 1)
            sats = [k + 1 for k in range(64) if masque >> (63 - k) & 1]
        sortie.append((bytes(t), typ, sats))
        i += n + 6
    return sortie


def lire_sortie(port, duree):
    """Se connecte à la sortie TCP de la Station et lit `duree` secondes."""
    c = socket.create_connection(('127.0.0.1', port), timeout=5)
    c.settimeout(0.3)
    fin = time.time() + duree * LENT
    d = b''
    while time.time() < fin:
        try:
            x = c.recv(65536)
            if x == b'':
                break
            d += x
        except socket.timeout:
            pass
    c.close()
    return trames_rtcm(d)


def msm_gal(trames):
    return [t for t in trames if t[2] is not None]


def blocage(s, actif=True):
    st, v = obtenir(s.port, '/api/osnma')
    return chaine(v)['blocking'] if st == 200 and chaine(v) else None


def titres(s):
    return [e['title'] for e in s.journal()]


def scenario_blocage_usurpation():
    """Satellite refusé par le récepteur : écarté de la copie servie dès que l'option est allumée."""
    s = Station('bloc_usurpation', {'actif': True, 'alerte': True})
    try:
        s.rx.choisir('bloc_usurpation.bin')
        attendre(s.port, lambda v: chaine(v) and chaine(v)['state'] == 'en_service', 20)
        t = msm_gal(lire_sortie(s.sortie, 5))
        verifier('blocage éteint (défaut) : des messages Galileo servis', len(t) >= 2, True)
        verifier('blocage éteint : E07 servi malgré le refus du récepteur', set(map(tuple, (x[2] for x in t))), {(2, 5, 7, 12)})
        brut_off = {x[0] for x in t}
        verifier('blocage éteint : compteurs à zéro', blocage(s)['dropped_satellites'], 0)
        s.connexion()
        st, b, _ = s.regler(b'{"bloquer":true}')
        verifier('allumer le blocage : accepté', (st, json.loads(b)['bloquer']), (200, True))
        time.sleep(2 * LENT)
        t = msm_gal(lire_sortie(s.sortie, 5))
        verifier('blocage allumé : des messages servis', len(t) >= 2, True)
        verifier('blocage allumé : E07 absent de tous les messages (CRC valides)', set(map(tuple, (x[2] for x in t))), {(2, 5, 12)})
        verifier('blocage allumé : messages différents de ceux de l\'original', bool({x[0] for x in t} & brut_off), False)
        b = blocage(s)
        verifier('API : satellites écartés', (b['enabled'], b['blocked_sats']), (True, ['E07']))
        verifier('API : compteurs', (b['rewritten_messages'] > 0, b['dropped_satellites'] > 0), (True, True))
        verifier('journal : blocage noté', 'Blocage OSNMA sur la chaîne base' in titres(s), True)
        verifier('journal : réglage noté', 'Lecture OSNMA : réglages changés' in titres(s), True)
        # éteindre : tout revient tout de suite, levée notée
        st, _, _ = s.regler(b'{"bloquer":false}')
        verifier('éteindre le blocage : accepté', st, 200)
        time.sleep(2 * LENT)
        t = msm_gal(lire_sortie(s.sortie, 4))
        verifier('blocage éteint de nouveau : E07 revient', set(map(tuple, (x[2] for x in t))), {(2, 5, 7, 12)})
        verifier('journal : levée notée', 'Blocage OSNMA levé sur la chaîne base' in titres(s), True)
        verifier('API : plus rien d\'écarté', blocage(s)['blocked_sats'], [])
        verifier('aucune commande envoyée au récepteur', s.rx.recu, 0)
    finally:
        s.arreter()


def scenario_blocage_service():
    """Tout est authentifié : l'option allumée ne change pas un seul octet de ce qui est servi."""
    s = Station('bloc_service', {'actif': True, 'alerte': True, 'bloquer': True})
    try:
        s.rx.choisir('bloc_service.bin')
        attendre(s.port, lambda v: chaine(v) and chaine(v)['state'] == 'en_service', 20)
        time.sleep(2 * LENT)
        t_on = lire_sortie(s.sortie, 5)
        verifier('tout authentifié, blocage allumé : messages Galileo servis', len(msm_gal(t_on)) >= 2, True)
        verifier('tout authentifié : les 4 satellites servis', set(map(tuple, (x[2] for x in msm_gal(t_on)))), {(2, 5, 7, 12)})
        s.connexion()
        st, _, _ = s.regler(b'{"bloquer":false}')
        time.sleep(2 * LENT)
        t_off = lire_sortie(s.sortie, 5)
        verifier('tout authentifié : mêmes octets des messages Galileo, option allumée ou éteinte', {x[0] for x in msm_gal(t_on)}, {x[0] for x in msm_gal(t_off)})
        verifier('tout authentifié : rien n\'a été réécrit ni supprimé', blocage(s)['rewritten_messages'] + blocage(s)['dropped_messages'], 0)
        verifier('aucune commande envoyée au récepteur', s.rx.recu, 0)
    finally:
        s.arreter()


def scenario_blocage_delai():
    """Satellite jamais authentifié : écarté seulement après le délai, repris quand il l'est."""
    # Sous valgrind (LENT = 8), la première lecture dure 4 × LENT = 32 s, plus que le délai de 30 s : E07
    # était écarté pendant la lecture « sous le délai ». Le délai suit donc LENT comme les autres attentes
    # (240 s sous valgrind, toujours 30 s sans) ; la borne « pas avant le délai » reste vérifiée sans valgrind.
    s = Station('bloc_delai', {'actif': True, 'alerte': True, 'bloquer': True, 'delai_s': 30 if LENT == 1.0 else int(30 * LENT)})
    try:
        s.rx.choisir('bloc_nonauth.bin')
        attendre(s.port, lambda v: chaine(v) and chaine(v)['state'] == 'en_service', 20)
        debut = time.time()
        t = msm_gal(lire_sortie(s.sortie, 4))
        verifier('non authentifié, sous le délai : E07 encore servi', set(map(tuple, (x[2] for x in t))), {(2, 5, 7, 12)})
        ecarte = None
        fin = time.time() + 60 * LENT
        while time.time() < fin:
            t = msm_gal(lire_sortie(s.sortie, 2))
            if t and all(7 not in x[2] for x in t):
                ecarte = time.time() - debut
                break
        verifier('non authentifié au-delà du délai : E07 écarté', ecarte is not None, True)
        if ecarte is not None and LENT == 1.0:
            verifier('écarté pas avant le délai réglé (30 s) moins la lecture', ecarte >= 20, True)
        verifier('délai : blocage noté au journal', 'Blocage OSNMA sur la chaîne base' in titres(s), True)
        # E07 devient authentifié : repris tout seul (après 10 s de tenue)
        s.rx.choisir('bloc_service.bin')
        v = None
        fin = time.time() + 40 * LENT
        repris = False
        while time.time() < fin and not repris:
            t = msm_gal(lire_sortie(s.sortie, 2))
            repris = bool(t) and all(x[2] == [2, 5, 7, 12] for x in t)
        verifier('authentifié : E07 repris tout seul', repris, True)
        verifier('reprise : levée notée au journal', 'Blocage OSNMA levé sur la chaîne base' in titres(s), True)
        verifier('aucune commande envoyée au récepteur', s.rx.recu, 0)
    finally:
        s.arreter()


def scenario_blocage_initialisation():
    """OSNMA pas encore en service dans le récepteur : on ne coupe rien, même après le délai."""
    s = Station('bloc_init', {'actif': True, 'alerte': True, 'bloquer': True, 'delai_s': 30})
    try:
        s.rx.choisir('bloc_initialisation.bin')
        attendre(s.port, lambda v: chaine(v) and chaine(v)['state'] == 'initialisation', 20)
        time.sleep(36 * LENT)
        t = msm_gal(lire_sortie(s.sortie, 4))
        verifier('initialisation, délai passé : aucun satellite écarté', set(map(tuple, (x[2] for x in t))), {(2, 5, 7, 12)})
        verifier('initialisation : aucun blocage', blocage(s)['blocked_sats'], [])
        verifier('aucune commande envoyée au récepteur', s.rx.recu, 0)
    finally:
        s.arreter()


def scenario_page():
    """La page Vigie « OSNMA » dans Chromium (scripts/test-station-vigie-osnma.cjs), sur la vraie Station."""
    s = Station('page')
    try:
        s.rx.choisir('bloc_usurpation.bin')
        script = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', 'scripts', 'test-station-vigie-osnma.cjs')
        env = dict(os.environ)
        env.setdefault('CSP_CHROME', '/usr/bin/google-chrome')
        # Un client sur la sortie TCP : le blocage ne s'évalue que pour une copie qu'on envoie à quelqu'un.
        client = socket.create_connection(('127.0.0.1', s.sortie), timeout=5)
        client.settimeout(0.3)
        arret = threading.Event()

        def vider():
            while not arret.is_set():
                try:
                    if client.recv(65536) == b'':
                        return
                except socket.timeout:
                    pass
                except OSError:
                    return
        fil = threading.Thread(target=vider, daemon=True)
        fil.start()
        try:
            r = subprocess.run(['node', script, '--station', f'http://127.0.0.1:{s.port}'], env=env)
        finally:
            arret.set()
            fil.join(timeout=3)
            client.close()
        verifier('page OSNMA dans Chromium', r.returncode, 0)
        verifier('aucune commande envoyée au récepteur', s.rx.recu, 0)
    finally:
        s.arreter()


def fichier_illisible():
    """osnma.json illisible : la Station démarre quand même, éteinte, et le dit."""
    s = Station('illisible', brut='{"actif": tru')
    try:
        s.rx.choisir('service.bin')
        time.sleep(3 * LENT)
        st, v = obtenir(s.port, '/api/osnma')
        verifier('illisible : Station en marche, éteinte', (st, v['enabled'], v['chains']), (200, False, []))
        s.connexion()
        st, b, _ = s.regler(b'{"actif":true}')
        verifier('illisible : un réglage valide le remplace', (st, json.loads(b)['actif']), (200, True))
    finally:
        s.arreter()


def main():
    global FLUX_DIR
    FLUX_DIR = os.path.join(RACINE, 'flux')
    os.makedirs(FLUX_DIR)
    if subprocess.run([FLUX, FLUX_DIR]).returncode != 0:
        raise SystemExit('osnma_flux a échoué')
    seul = os.environ.get('OSNMA_SEUL')  # mise au point : un seul scénario, par son nom
    essais = [
        ('defaut', scenario_defaut),
        ('sans_osnma', lambda: scenario('sans_osnma', 'sans_osnma.bin', 'non_disponible', alerte=(False, None))),
        ('service', lambda: scenario('service', 'service.bin', 'en_service', ['E02', 'E05', 'E12'], [], (False, None))),
        ('usurpation', lambda: scenario('usurpation', 'usurpation.bin', 'en_service', ['E02', 'E05'], ['E07'],
                                        (True, 'usurpation'), apres=apres_usurpation)),
        ('echec', lambda: scenario('echec', 'echec.bin', 'echec', alerte=(True, 'echec'))),
        ('desactive', lambda: scenario('desactive', 'desactive.bin', 'desactive', alerte=(False, None))),
        ('usurpation_sans_alerte', lambda: scenario('usurpation_sans_alerte', 'usurpation.bin', 'en_service',
                                                    ['E02', 'E05'], ['E07'], (False, None), reglages={'actif': True})),
        ('initialisation', lambda: scenario('initialisation', 'initialisation.bin', 'initialisation',
                                            alerte=(False, None), reglages={'actif': True, 'alerte': True, 'delai_s': 30},
                                            apres=apres_initialisation)),
        ('illisible', fichier_illisible),
        ('bloc_usurpation', scenario_blocage_usurpation),
        ('bloc_service', scenario_blocage_service),
        ('bloc_delai', scenario_blocage_delai),
        ('bloc_initialisation', scenario_blocage_initialisation),
        ('page', scenario_page),
    ]
    try:
        for nom, f in essais:
            if not seul or nom == seul:
                f()
    finally:
        shutil.rmtree(RACINE, ignore_errors=True)
    print(f"banc OSNMA : {COMPTE['ok'] + COMPTE['ko']} vérifications, {COMPTE['ko']} écart(s)")
    sys.exit(1 if COMPTE['ko'] else 0)


main()

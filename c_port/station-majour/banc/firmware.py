"""Banc du point 5 de la tranche 2 : mise à jour du firmware d'un récepteur (firmware.rs,
firmware_unicore.rs). Le pilote Rust (`station-majour-oracle banc-fw`, qui appelle
`firmware::upgrade` / `firmware_unicore::upgrade` sur une `TcpStream`) et le pilote C
(`banc_firmware`, procédure dans un fil et rappel dans la boucle libevent) parlent chacun à son
faux récepteur scripté sur 127.0.0.1 (même script, ports distincts), en même temps. Sont comparés :
la sortie (rapport JSON ou erreur), la ligne de journal `firmware.jsonl` et tous les octets reçus
par le faux récepteur. Masqués (forme vérifiée) : durées mesurées (`*_ms`), date du journal, port.
Les répétitions de « T@T@… » (Unicore, au rythme d'une lecture de 20 ms) sont comptées en une.

Jamais de vrai récepteur : à lancer dans l'espace de noms réseau sans sortie
(station-miseenroute/banc/sans-reseau). Les scénarios tournent en parallèle (le Rust attend 5 s
fixes avant chaque relecture d'identité).
Usage : python3 -I banc/firmware.py <oracle Rust> <banc_firmware C> [préfixe C…]

Banc figé (sortie du Rust, étape 5 ; c_port/tools/banc_gel.py) : `BANC_GEL=geler` lance le pilote
et les doublures de l'oracle Rust aux deux places ; `BANC_GEL=gel` lance le pilote C aux deux
places, jugé point par point contre la référence, et les doublures de la Station C
(`rtkc-station --simulate-septentrio | --simulate-unicore`, même procédure que
`firmware::Simulator`, redémarrage simulé en 3 s au lieu de 0,5 s : durées masquées) ; le premier
argument est alors la Station C :
  BANC_GEL=gel BANC_GEL_REF=… python3 -I banc/firmware.py <rtkc-station C> <banc_firmware C> [préfixe C…]"""
import importlib.util
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import threading
import time

RUST, CBIN = sys.argv[1], sys.argv[2]
PREFIXE = sys.argv[3:]
RACINE = f'/tmp/essai-0/smj-fw-{os.getpid():07d}'
COMPTE = {'comparaisons': 0, 'ecarts': 0}
VERROU = threading.Lock()
GEL = os.environ.get('BANC_GEL', '')


def pilote(cote):
    """Pilote de la place `cote` : l'oracle Rust (`banc-fw`) ou le pilote C (banc_firmware). Figé :
    le même programme aux deux places (Rust au gel, C au rejeu), le préfixe à la place C seule."""
    if cote == 'rust' and GEL != 'gel':
        return [RUST, 'banc-fw']
    if cote == 'c' and GEL == 'geler':
        return [RUST, 'banc-fw']
    return (PREFIXE if cote == 'c' else []) + [CBIN]


def doublure(marque, adresse, fichier):
    """Doublure du dépôt : celle de l'oracle Rust, ou celle de la Station C au rejeu figé."""
    if GEL == 'gel':
        return [RUST, '--simulate-septentrio' if marque == 'sept' else '--simulate-unicore', adresse, fichier]
    return [RUST, 'banc-fw', f'sim-{marque}', adresse, fichier]


def charger_gel():
    """Juge du banc figé (c_port/tools/banc_gel.py) : sans BANC_GEL, rien ne change."""
    if 'banc_gel' not in sys.modules:
        s = importlib.util.spec_from_file_location(
            'banc_gel', os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../tools/banc_gel.py'))
        m = importlib.util.module_from_spec(s)
        sys.modules['banc_gel'] = m
        s.loader.exec_module(m)
    return sys.modules['banc_gel']


def comparer(nom, a, b, detail=''):
    """Un point de mesure (appelé sous VERROU) : rend vrai si les deux places sont d'accord."""
    COMPTE['comparaisons'] += 1
    if a != b:
        COMPTE['ecarts'] += 1
        print(f'ÉCART {nom}\n  Rust : {str(a)[:1500]}\n  C    : {str(b)[:1500]}{detail}')
        return False
    return True
RTCM = bytes([0xD3, 0x00, 0x02, 0x3E, 0xD0, 0x11, 0x22, 0x33])


# ---- faux récepteur Septentrio -----------------------------------------------------------------
class Sept:
    def __init__(self, cfg, expected):
        self.c = cfg
        self.expected = expected
        self.fw = cfg.get('firmware', '4.14.10.1')
        self.logged = cfg.get('login') is None
        self.nlif = 0
        self.upgraded = False

    def ident(self, how):
        p = self.c.get('product', 'mosaic-X5').encode() if isinstance(self.c.get('product', 'mosaic-X5'), str) \
            else self.c['product']
        fw = self.fw.encode()
        prompt = self.c.get('prompt', b'USB1>')
        if how == 'mute':
            return b''
        if how == 'noproduct':
            return RTCM + b'$R: lif, Identification\r\nSerial number: 1\r\nFirmware version: ' + fw + b'\r\n' + prompt
        body = (b'$R: lif, Identification\r\nProduct: ' + p + b'\r\nSerial number: 3081234\r\n'
                + (b'' if how == 'nofw' else b'Firmware version: ' + fw + b'\r\n') + b'hwplatform: ' + p + b'\r\n')
        if how in ('noprompt', 'nofw'):
            return RTCM + body
        if how == 'noise':
            return bytes((i * 37 + 11) % 251 for i in range(70000)).replace(b'$', b'#') + body + prompt
        if how == 'echo-tard':
            return b'bruit\r\nProduct: faux\r\n' + body + prompt
        return RTCM + body + prompt

    def commande(self, conn, cmd):
        """Rend 'file' si le fichier doit être lu, 'close' pour couper."""
        low = cmd.lower()
        if low.startswith('lif'):
            self.nlif += 1
            if self.upgraded:
                k = self.nlif - self.lif_at_upgrade
                how = 'mute' if k <= self.c.get('ignore_after', 0) or self.c.get('dead_after') else 'normal'
            else:
                seq = self.c.get('lif', [])
                how = seq[self.nlif - 1] if self.nlif - 1 < len(seq) else 'normal'
            if how == 'close':
                return 'close'
            conn.sendall(self.ident(how))
        elif low.startswith('login'):
            if self.c.get('login_reply') == 'mute':
                return None
            ok = self.c.get('login') is not None and cmd == f"login, {self.c['login'][0]}, {self.c['login'][1]}"
            self.logged |= ok
            r = '$R: login\r\n' if ok else f'$R? login: Invalid user name or password {cmd}!\r\n'
            conn.sendall((r + 'USB1>').encode())
        elif low.startswith('exe') and not self.logged:
            name = cmd.split(',')[0].strip()
            conn.sendall(f'$R? {name}: Not authorized! Please use the "login" command to create a user and '
                         f'get authorization.\r\n'.encode())
        elif low.startswith('exeresetreceiver, upgrade'):
            up = self.c.get('upgrade', 'ok')
            if up == 'invalid':
                conn.sendall(b'$R? exeResetReceiver: Invalid argument\r\nUSB1>')
            elif up == 'silence':
                pass
            else:
                conn.sendall(b'$R: exeResetReceiver, Upgrade, none\r\nReady for SUF download...\r\n')
                return 'file'
        elif cmd:
            conn.sendall(f'$R? {cmd}: Unknown command\r\n'.encode())
        return None

    def servir(self, conn, rec):
        pending = b''
        while True:
            d = conn.recv(65536)
            if not d:
                return
            rec.extend(d)
            pending += d
            while b'\n' in pending:
                line, pending = pending.split(b'\n', 1)
                cmd = line.replace(b'\r', b'').decode('utf-8', 'replace').strip()
                r = self.commande(conn, cmd)
                if r == 'close':
                    return
                if r == 'file':
                    need = len(self.expected)
                    if self.c.get('upgrade') == 'closemid':
                        need = 1000
                    got = pending[:need]
                    pending = pending[need:]
                    while len(got) < need:
                        d = conn.recv(65536)
                        if not d:
                            return
                        rec.extend(d)
                        take = need - len(got)
                        got += d[:take]
                        pending += d[take:]
                    if self.c.get('upgrade') == 'closemid':
                        # Relevé arrêté aux 1 000 octets lus (le reste dépend du découpage TCP).
                        if pending:
                            del rec[len(rec) - len(pending):]
                        # « jusquau_bout » (rxjob.py) : le fichier entier est arrivé avant la coupure ; le
                        # nombre d'octets que la Station annonce ne dépend plus du moment de la coupure. Sans
                        # lui, coupure tout de suite : `fichier_recu` compte ce qui a été lu, rien de plus.
                        self.fichier_recu = len(got) + len(pending)
                        while self.c.get('jusquau_bout') and self.fichier_recu < len(self.expected):
                            d = conn.recv(65536)
                            if not d:
                                return
                            self.fichier_recu += len(d)
                        # Remise à zéro franche (sans FIN avant : « Connection reset by peer » à
                        # coup sûr, des deux côtés ; un FIN d'abord donnerait parfois EPIPE).
                        conn.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, b'\x01\x00\x00\x00\x00\x00\x00\x00')
                        return
                    time.sleep(self.c.get('restart', 0.3))
                    self.lif_at_upgrade = self.nlif
                    self.upgraded = True
                    if got == self.expected:
                        self.fw = self.c.get('new_firmware', '4.15.0')
                        conn.sendall(b'Upgrade successful, restarting...\r\n')
                    else:
                        conn.sendall(b'Invalid upgrade file, restarting in normal mode\r\n')


class Faux:
    """Faux récepteur sur 127.0.0.1 : une connexion, octets reçus relevés."""

    def __init__(self, fabrique):
        self.s = socket.socket()
        self.s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.s.bind(('127.0.0.1', 0))
        self.s.listen(4)
        self.s.settimeout(1.0)
        self.port = self.s.getsockname()[1]
        self.rec = bytearray()
        self.fabrique = fabrique
        self.servi = None  # le récepteur simulé de la connexion
        self.fini = False
        self.t = threading.Thread(target=self.run, daemon=True)
        self.t.start()

    def run(self):
        while not self.fini:
            try:
                conn, _ = self.s.accept()
            except (socket.timeout, OSError):
                continue
            try:
                self.servi = self.fabrique()
                self.servi.servir(conn, self.rec)
            except OSError:
                pass
            finally:
                try:
                    conn.close()
                except OSError:
                    pass
            return

    def stop(self):
        self.fini = True
        self.t.join(5)
        self.s.close()


# ---- comparaison -------------------------------------------------------------------------------
def masque(s, port):
    s = re.sub(r'"(ready_ms|send_ms|restart_ms|menu_ms)":\d+', r'"\1":@', s)
    s = re.sub(r'"at_utc":"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ"', '"at_utc":"@"', s)
    return s.replace(f'127.0.0.1:{port}', '127.0.0.1:@')


def releve(rec):
    """Octets reçus, « T@ » répétés comptés en un."""
    return re.sub(rb'(T@)+', b'T@', bytes(rec)).hex()


def lancer(cmd, faux, d):
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=300)
    faux.stop()
    j = ''
    if os.path.exists(f'{d}/firmware.jsonl'):
        with open(f'{d}/firmware.jsonl', encoding='utf-8') as f:
            j = f.read()
    return {'sortie': masque(p.stdout.decode('utf-8', 'replace'), faux.port),
            'journal': masque(j, faux.port), 'octets': releve(faux.rec),
            'stderr': p.stderr.decode('utf-8', 'replace')[-2000:], 'code': p.returncode}


def resume(sortie):
    """Ligne affichée : réussite et message seulement."""
    m = re.search(r'"ok":(true|false),"message":"((?:[^"\\]|\\.)*)"', sortie)
    return f'ok={m.group(1)} « {m.group(2)} »' if m else sortie.strip()[:200]


def ecrire(chemin, octets):
    with open(chemin, 'wb') as f:
        f.write(octets)


def scenario(nom, marque, fichier, contenu, args, fabrique, attendu=None):
    d = f'{RACINE}/{nom}'
    res = {}
    for cote in ('rust', 'c'):
        os.makedirs(f'{d}/{cote}')
        ecrire(f'{d}/{cote}/{fichier}', contenu)
    fr, fc = Faux(fabrique), Faux(fabrique)
    cmd_r = pilote('rust') + [marque, f'127.0.0.1:{fr.port}', f'{d}/rust/{fichier}'] + args + [f'{d}/rust']
    cmd_c = pilote('c') + [marque, f'127.0.0.1:{fc.port}', f'{d}/c/{fichier}'] + args + [f'{d}/c']
    t = threading.Thread(target=lambda: res.__setitem__('c', lancer(cmd_c, fc, f'{d}/c')))
    t.start()
    res['rust'] = lancer(cmd_r, fr, f'{d}/rust')
    t.join()
    r, c = res['rust'], res['c']
    with VERROU:
        for k in ('sortie', 'journal', 'octets'):
            comparer(f'{nom} [{k}]', r[k].replace(f'{d}/rust', '@d'), c[k].replace(f'{d}/c', '@d'),
                     f'\n  stderr C : {c["stderr"]}')
        if attendu is not None:
            COMPTE['comparaisons'] += 1
            if attendu not in r['sortie']:
                COMPTE['ecarts'] += 1
                print(f'ATTENDU {nom} : « {attendu} » absent de {r["sortie"][:600]}')
        if c['code'] != 0:
            COMPTE['ecarts'] += 1
            print(f'CODE {nom} : pilote C {c["code"]} ; {c["stderr"]}')
        print(f'  {nom} : {resume(r["sortie"])}')


def sept(nom, cfg, args=None, contenu=None, envoye=None, fichier='mosaic-x5-4.15.0.suf', attendu=None):
    contenu = contenu if contenu is not None else bytes((i * 7) % 251 for i in range(5000))
    exp = envoye if envoye is not None else contenu
    a = {'identify': '1500', 'ready': '2000', 'chunk': '1000', 'restart': '20000', 'version': '-', 'product': '-',
         'user': '-', 'password': '-'}
    a.update(args or {})
    argv = [a['identify'], a['ready'], a['chunk'], a['restart'], a['version'], a['product'], a['user'], a['password']]
    return lambda: scenario(nom, 'sept', fichier, contenu, argv, lambda: Sept(cfg, exp), attendu)


def scenarios_sept():
    bad = bytes((i * 7) % 251 for i in range(5000))
    bad = bad[:2500] + bytes([bad[2500] ^ 0xFF]) + bad[2501:]
    s = [
        sept('s-ok', {}, attendu='4.14.10.1 → 4.15.0'),
        sept('s-ok-attendue', {}, {'version': '4.15.0'}),
        sept('s-fichier-refuse', {}, envoye=bad, attendu='inchangée'),
        sept('s-autre-version', {}, {'version': '9.9'}, attendu='version attendue'),
        sept('s-deja', {}, {'version': '4.14.10.1'}, attendu='déjà installée'),
        sept('s-autre-produit', {}, {'product': 'PolaRx5'}),
        sept('s-produit-casse', {}, {'product': ' MOSAIC-x5 '}),
        sept('s-sans-produit', {'lif': ['noproduct']}, {'product': 'mosaic-X5'}),
        sept('s-muet', {'lif': ['mute']}, {'identify': '500'}, attendu='ne répond pas'),
        sept('s-coupe', {'lif': ['close']}),
        sept('s-login-exige', {'login': ('base', 'bon-mot')}, attendu='4.15'),
        sept('s-login-faux', {'login': ('base', 'bon-mot')}, {'user': 'base', 'password': 'faux-mot'},
             attendu='connexion refusée'),
        sept('s-login-bon', {'login': ('base', 'bon-mot')}, {'user': 'base', 'password': 'bon-mot'}),
        sept('s-login-muet', {'login': ('base', 'bon-mot'), 'login_reply': 'mute'},
             {'user': 'base', 'password': 'bon-mot', 'identify': '600'}),
        sept('s-reset-refuse', {'upgrade': 'invalid'}),
        sept('s-pas-pret', {'upgrade': 'silence'}, {'ready': '700'}),
        sept('s-pas-de-retour', {'dead_after': True}, {'restart': '5500', 'identify': '400'}),
        sept('s-retour-second', {'ignore_after': 1}, {'identify': '500'}),
        sept('s-coupe-envoi', {'upgrade': 'closemid'}, contenu=bytes(range(256)) * 16384),
        # 70 ko de bruit avant la réponse : sous valgrind, le C met plus que le délai par défaut à
        # relire le tampon ; délai d'identification allongé (pour les deux) dans ce seul cas.
        sept('s-bruit', {'lif': ['noise']}, {'identify': '30000'} if PREFIXE else {}),
        sept('s-sans-invite', {'lif': ['noprompt']}),
        sept('s-sans-version', {'lif': ['nofw']}, {'identify': '700'}),
        sept('s-echo-tard', {'lif': ['echo-tard']}),
        sept('s-octet-par-octet', {}, {'chunk': '1'}, contenu=bytes(range(256)) * 4),
        sept('s-bloc-nul', {}, {'chunk': '0'}, contenu=b'abc'),
        sept('s-produit-utf8', {'product': b'mosa\xffic \xe2\x80\x83X5\x00'}),
        sept('s-pas-suf', {}, fichier='firmware.bin'),
        sept('s-vide', {}, contenu=b''),
    ]
    return s


def tirer_port():
    """Un port libre de 127.0.0.1, tiré par le noyau puis rendu."""
    s = socket.socket()
    s.bind(('127.0.0.1', 0))
    port = s.getsockname()[1]
    s.close()
    return port


def ecoute(pid, port):
    """Vrai si le processus `pid` écoute lui-même sur le port TCP `port` (lu dans /proc, Linux)."""
    prises = set()
    with open('/proc/net/tcp') as f:
        for ligne in f.readlines()[1:]:
            c = ligne.split()
            if c[3] == '0A' and int(c[1].split(':')[1], 16) == port:
                prises.add(f'socket:[{c[9]}]')
    try:
        fds = os.listdir(f'/proc/{pid}/fd')
    except OSError:
        return False
    for fd in fds:
        try:
            if os.readlink(f'/proc/{pid}/fd/{fd}') in prises:
                return True
        except OSError:
            pass
    return False


def lancer_doublure(commande, tirer=tirer_port):
    """Lance la doublure `commande(port)` sur 127.0.0.1 et rend (processus, port) quand elle répond.

    Le port est tiré puis rendu avant le lancement : entre-temps, un autre scénario (les scénarios
    tournent en parallèle) peut le prendre. Le port n'est donc gardé que quand /proc montre que la
    doublure elle-même y écoute ; sinon elle est arrêtée et relancée sur un autre port."""
    for _ in range(20):
        port = tirer()
        p = subprocess.Popen(commande(port), stderr=subprocess.DEVNULL)
        for _ in range(100):
            if p.poll() is not None or ecoute(p.pid, port):
                break
            time.sleep(0.05)
        if p.poll() is None and ecoute(p.pid, port):
            # Connexion d'essai, comme avant : la doublure la sert, puis attend la suivante.
            socket.create_connection(('127.0.0.1', port), 0.2).close()
            return p, port
        p.kill()
        p.wait()
    raise RuntimeError('doublure : pas lancée en 20 essais')


def essai_lancer_doublure():
    """Un port tiré puis pris par un autre scénario avant la doublure n'est jamais rendu au banc."""
    autre = socket.socket()
    autre.bind(('127.0.0.1', 0))
    autre.listen(4)
    pris = autre.getsockname()[1]
    tirages = iter([pris, tirer_port()])
    attente = ('import socket, sys, time\n'
               's = socket.socket()\n'
               's.bind(("127.0.0.1", int(sys.argv[1])))\n'
               's.listen(4)\n'
               'while True:\n'
               '    s.accept()[0].close()\n')
    p, port = lancer_doublure(lambda q: [sys.executable, '-I', '-c', attente, str(q)], lambda: next(tirages))
    vivant = p.poll() is None
    p.kill()
    p.wait()
    autre.close()
    with VERROU:
        COMPTE['comparaisons'] += 1
        if port == pris or not vivant:
            COMPTE['ecarts'] += 1
            print(f'ÉCART essai_lancer_doublure : port {port} (pris par un autre : {pris}), doublure vivante : {vivant}')
        else:
            print('  essai_lancer_doublure : port pris évité, doublure lancée sur un autre')


def sim_sept():
    """Les deux pilotes contre la doublure du dépôt (`firmware::Simulator`, lancée par l'oracle)."""
    nom = 's-doublure'
    d = f'{RACINE}/{nom}'
    contenu = bytes((i * 13) % 251 for i in range(9000))
    sorties = {}
    for cote in ('rust', 'c'):
        os.makedirs(f'{d}/{cote}')
        ecrire(f'{d}/{cote}/m.suf', contenu)
    procs = []
    for cote in ('rust', 'c'):
        p, port = lancer_doublure(lambda q, cote=cote: doublure('sept', f'127.0.0.1:{q}', f'{d}/{cote}/m.suf'))
        procs.append(p)
        sorties[cote] = port
    # La connexion d'essai ci-dessus a été servie (et fermée) : la doublure attend la suivante.
    args = ['1500', '2000', '4096', '20000', '-', '-', '-', '-']
    res = {}

    def un(cote, cmd):
        p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120)
        res[cote] = masque(p.stdout.decode(), sorties[cote])
    tc = threading.Thread(target=un, args=('c', pilote('c') + ['sept', f'127.0.0.1:{sorties["c"]}',
                                                              f'{d}/c/m.suf'] + args + [f'{d}/c']))
    tc.start()
    un('rust', pilote('rust') + ['sept', f'127.0.0.1:{sorties["rust"]}', f'{d}/rust/m.suf'] + args + [f'{d}/rust'])
    tc.join()
    for p in procs:
        p.kill()
        p.wait()
    with VERROU:
        a, b = res['rust'].replace(f'{d}/rust', '@d'), res['c'].replace(f'{d}/c', '@d')
        if comparer(nom, a, b) and '"ok":true' not in a:
            COMPTE['ecarts'] += 1
            print(f'ÉCHEC {nom} : « "ok":true » absent\n  {a}')
        print(f'  {nom} : {a[:150].strip()}')



# ---- faux récepteur Unicore (chargeur XMODEM-1K, somme « − 1 ») --------------------------------
MENU = b'\r\n1. write efuse from uart\r\n2. download to flash\r\n6. exit\r\n> '


def paquet_ok(p, seq):
    s = (sum(p[:1027]) - 1) & 0xFF
    return p[0] == 0x02 and p[1] == seq and p[2] == 0xFF - seq and p[1027] == s


class Uni:
    def __init__(self, cfg, expected):
        self.c = cfg
        self.expected = expected
        self.model = cfg.get('model', 'UM980')
        self.fw = cfg.get('firmware', 'R4.10Build11833')
        self.mode = 'line'
        self.nver = 0
        self.left = False
        self.got = b''
        self.seq = 1
        self.npkt = 0
        self.tries = {}
        self.bad = False

    def versiona(self, conn):
        self.nver += 1
        seq = self.c.get('version', [])
        how = seq[self.nver - 1] if self.nver - 1 < len(seq) else 'normal'
        if (self.left and self.c.get('dead_after')) or how == 'mute':
            return
        conn.sendall(f'#VERSIONA,COM1,0,97.0,FINE,2290,375490,0,0,18,813;"{self.model}","{self.fw}",'
                     f'"ff3bac1f0b56c5a5","2023/01/19","00:35:59"*a2d9\r\n'.encode())

    def quitter(self, conn):
        conn.sendall(b'resetting the cpu\r\n')
        time.sleep(0.3)
        conn.sendall(b'$devicename,COM1*67\r\n')
        self.left = True
        self.mode = 'line'

    def servir(self, conn, rec):
        pending = b''
        while True:
            d = conn.recv(65536)
            if not d:
                return
            rec.extend(d)
            pending += d
            while True:
                if self.mode == 'line':
                    if b'\n' not in pending:
                        break
                    line, pending = pending.split(b'\n', 1)
                    cmd = line.replace(b'\r', b'').decode('utf-8', 'replace').strip()
                    if cmd.upper() == 'VERSIONA':
                        self.versiona(conn)
                    elif cmd.upper() == 'RESET':
                        conn.sendall(b'\r\nbooting...\r\n')
                        if self.c.get('reset') == 'never':
                            conn.sendall(b'$devicename,COM1*67\r\n')
                            self.mode = 'sourd'
                        else:
                            self.mode = 'trigger'
                    elif cmd and 'T@' not in cmd:
                        conn.sendall(f'$command,{cmd},response: PARSING FAILD NO MATCHING FUNC  {cmd}*00\r\n'.encode())
                elif self.mode == 'sourd':
                    pending = b''
                    break
                elif self.mode == 'trigger':
                    if b'T@' not in pending:
                        break
                    pending = b''
                    conn.sendall(MENU)
                    self.mode = 'menu'
                elif self.mode == 'menu':
                    if b'6' in pending:
                        pending = b''
                        self.quitter(conn)
                        break
                    if b'2' not in pending:
                        pending = b''
                        break
                    pending = b''
                    dl = self.c.get('download', 'ok')
                    if dl != 'nodl':
                        conn.sendall(b'download to flash, waiting for file\r\n')
                    if dl == 'ok':
                        time.sleep(0.1)
                        conn.sendall(b'\x15')
                    self.mode = 'xmodem'
                elif self.mode == 'xmodem':
                    if not pending:
                        break
                    if pending[:1] == b'6':
                        pending = b''
                        self.quitter(conn)
                        break
                    if pending[:1] == b'\x04':
                        pending = b''
                        n = len(self.expected)
                        ok = not self.bad and self.got[:n] == self.expected and len(self.got) >= n
                        time.sleep(0.3)
                        v = self.c.get('verify', 'auto')
                        if v == 'silent':
                            self.mode = 'menu'
                            break
                        if ok:
                            self.fw = self.c.get('new_firmware', 'R4.10Build20739')
                            msg = b'backup succeed\r\n'
                        else:
                            msg = b'backup failed, image check error\r\n'
                        if v == 'meme-envoi':
                            conn.sendall(msg + MENU)
                        else:
                            conn.sendall(msg)
                            time.sleep(0.1)
                            conn.sendall(MENU)
                        self.mode = 'menu'
                        break
                    if pending[:1] != b'\x02':
                        pending = pending[1:]
                        continue
                    if len(pending) < 1028:
                        break
                    p, pending = pending[:1028], pending[1028:]
                    k = self.npkt + 1
                    t = self.tries.get(k, 0)
                    self.tries[k] = t + 1
                    if self.c.get('can_at') == k:
                        conn.sendall(b'\x18')
                        continue
                    if t < self.c.get('nak_at', {}).get(k, 0):
                        conn.sendall(b'\x15')
                        continue
                    if t < self.c.get('silent_at', {}).get(k, 0):
                        continue
                    if not paquet_ok(p, self.seq):
                        conn.sendall(b'\x15')
                        continue
                    self.got += p[3:1027]
                    self.seq = (self.seq + 1) & 0xFF
                    self.npkt += 1
                    conn.sendall(b'\x06')


def uni(nom, cfg, args=None, payload=None, envoye=None, fichier='UM980_R4.10Build20739.pkg', produit=b'UM980',
        brut=None, attendu=None):
    payload = payload if payload is not None else bytes((i * 13) % 251 for i in range(3000))
    entete = bytearray(0xC0)
    entete[:4] = b'\xa5\xa4\xa3\xa2'
    entete[0x9C:0x9C + len(produit)] = produit
    contenu = brut if brut is not None else bytes(entete) + payload
    exp = envoye if envoye is not None else contenu
    a = {'version': '1500', 'menu': '3000', 'ack': '2000', 'verify': '3000', 'restart': '3000', 'build': '20739'}
    a.update(args or {})
    argv = [a['version'], a['menu'], a['ack'], a['verify'], a['restart'], a['build']]
    return lambda: scenario(nom, 'unicore', fichier, contenu, argv, lambda: Uni(cfg, exp), attendu)


def scenarios_unicore():
    pl = bytes((i * 13) % 251 for i in range(3000))
    bad = bytearray(0xC0)
    bad[:4] = b'\xa5\xa4\xa3\xa2'
    bad[0x9C:0xA1] = b'UM980'
    bad = bytes(bad) + pl[:100] + bytes([pl[100] ^ 1]) + pl[101:]
    return [
        uni('u-ok', {}, attendu='R4.10Build11833 → R4.10Build20739'),
        uni('u-ok-sans-build', {}, {'build': '-'}),
        uni('u-corrompu', {}, envoye=bad, attendu='« backup succeed » absent'),
        uni('u-autre-produit', {'model': 'UM982'}, attendu='UM982'),
        uni('u-casse', {'model': 'um980'}),
        uni('u-deja', {'firmware': 'R4.10Build20739'}, attendu='déjà installé'),
        uni('u-muet', {'version': ['mute']}, {'version': '500'}, attendu='ne répond pas'),
        uni('u-pas-de-menu', {'reset': 'never'}, {'menu': '1500'}, attendu='menu du chargeur'),
        uni('u-pas-download', {'download': 'nodl'}, attendu='download to'),
        uni('u-pas-de-nak', {'download': 'nonak'}, attendu='0x15'),
        uni('u-can', {'can_at': 2}, attendu='annulé'),
        uni('u-nak-4', {'nak_at': {1: 4}}, attendu='trois fois'),
        uni('u-nak-1', {'nak_at': {2: 1}}),
        uni('u-silence', {'silent_at': {2: 9}}, {'ack': '800'}, attendu="pas d'ACK"),
        uni('u-silence-1', {'silent_at': {1: 1}}, {'ack': '800'}),
        uni('u-verif-muette', {'verify': 'silent'}, {'verify': '1000'}),
        uni('u-pas-de-retour', {'dead_after': True}, {'restart': '1500', 'version': '500'}, attendu='dans les 1 s'),
        uni('u-autre-build', {}, {'build': '1'}, attendu='build attendu 1'),
        uni('u-meme-envoi', {'verify': 'meme-envoi'}),
        uni('u-gros', {}, payload=bytes((i * 7 + 3) % 256 for i in range(300 * 1024 + 5))),
        uni('u-pas-pkg', {}, fichier='x.suf'),
        uni('u-sans-entete', {}, brut=b'\x00' * 300),
        uni('u-vide', {}, brut=b''),
    ]


def sim_unicore():
    """Les deux pilotes contre la doublure du dépôt (`firmware_unicore::Simulator`)."""
    nom = 'u-doublure'
    d = f'{RACINE}/{nom}'
    entete = bytearray(0xC0)
    entete[:4] = b'\xa5\xa4\xa3\xa2'
    entete[0x9C:0xA1] = b'UM980'
    contenu = bytes(entete) + bytes((i * 11) % 251 for i in range(2500))
    ports = {}
    procs = []
    for cote in ('rust', 'c'):
        os.makedirs(f'{d}/{cote}')
        ecrire(f'{d}/{cote}/u.pkg', contenu)
        p, port = lancer_doublure(lambda q, cote=cote: doublure('unicore', f'127.0.0.1:{q}', f'{d}/{cote}/u.pkg'))
        procs.append(p)
        ports[cote] = port
    args = ['1500', '3000', '3000', '5000', '5000', '20739']
    res = {}

    def un(cote, cmd):
        p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120)
        res[cote] = masque(p.stdout.decode(), ports[cote])
    tc = threading.Thread(target=un, args=('c', pilote('c') + ['unicore', f'127.0.0.1:{ports["c"]}',
                                                              f'{d}/c/u.pkg'] + args + [f'{d}/c']))
    tc.start()
    un('rust', pilote('rust') + ['unicore', f'127.0.0.1:{ports["rust"]}', f'{d}/rust/u.pkg'] + args + [f'{d}/rust'])
    tc.join()
    for p in procs:
        p.kill()
        p.wait()
    with VERROU:
        a, b = res['rust'].replace(f'{d}/rust', '@d'), res['c'].replace(f'{d}/c', '@d')
        if comparer(nom, a, b) and '"ok":true' not in a:
            COMPTE['ecarts'] += 1
            print(f'ÉCHEC {nom} : « "ok":true » absent\n  {a}')
        print(f'  {nom} : {a[:150].strip()}')


def main():
    essai_lancer_doublure()
    os.makedirs(RACINE)
    taches = scenarios_sept() + [sim_sept] + scenarios_unicore() + [sim_unicore]
    fils = [threading.Thread(target=f) for f in taches]
    t0 = time.time()
    for f in fils:
        f.start()
    for f in fils:
        f.join()
    shutil.rmtree(RACINE, ignore_errors=True)
    COMPTE['ecarts'] += JUGE.fin(COMPTE['ecarts'])
    print(f'banc firmware : {len(taches)} scénarios, {COMPTE["comparaisons"]} comparaisons, '
          f'{COMPTE["ecarts"]} écarts ({time.time() - t0:.0f} s)')
    sys.exit(1 if COMPTE['ecarts'] else 0)


JUGE = charger_gel().juge('majour-firmware', globals())
if __name__ == '__main__':
    main()

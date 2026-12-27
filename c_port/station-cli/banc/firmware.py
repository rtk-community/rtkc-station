"""Banc des commandes de firmware de l'exécutable (lot A, tranche 2, point 7) : doublures
--simulate-septentrio et --simulate-unicore (firmware.rs, firmware_unicore.rs : `Simulator`),
--upgrade-firmware (lib.rs : `upgrade_firmware`) et --launcher-guard (update.rs :
`launcher_guard`) et le chien de garde au premier démarrage (Rust, setup.rs :
`WatchdogKeepalive::start`). Exécutables Rust et C lancés chacun dans son dossier, avec les mêmes arguments,
la même entrée et les mêmes fichiers ; chacun parle à sa propre doublure sur 127.0.0.1. Sont
comparés : code de sortie, sorties, octets reçus de la doublure, fichiers écrits (journal
firmware.jsonl masqué), arguments et descripteurs reçus par le script du lanceur. Masqués : dates
et durées.

À lancer dans un espace de noms réseau sans sortie (station-miseenroute/banc/sans-reseau).
Usage : python3 -I firmware.py <rtkc-station Rust> <dossier de l'exécutable C>
(SCL_VALGRIND : préfixe des commandes C, valgrind)."""
import importlib.util
import os
import re
import shlex
import shutil
import socket
import stat
import subprocess
import sys
import time

RUST = sys.argv[1]
CDIR = sys.argv[2]
RUSTDIR = os.path.dirname(RUST)
PREFIXE = shlex.split(os.environ.get('SCL_VALGRIND', ''))
RACINE = f'/tmp/essai-0/sclfw-banc-{os.getpid():07d}'
COMPTE = {'comparaisons': 0, 'ecarts': 0}
SEULS = [s for s in os.environ.get('SCL_SCENARIOS', '').split(',') if s]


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
        print(f'ÉCART {nom}\n  Rust : {str(a)[:3000]}\n  C    : {str(b)[:3000]}')


def binaire(qui):
    return [os.path.join(RUSTDIR, 'rtkc-station')] if qui == 'R' else PREFIXE + [
        os.path.join(CDIR, 'rtkc-station')]


def environ(d):
    e = {k: v for k, v in os.environ.items() if not k.startswith(('RUST_', 'STATION_', 'SCL_', 'RTKC_'))}
    e['HOME'] = d
    materiel = d + '.ports'
    os.makedirs(materiel + '/sys/class/tty', exist_ok=True)
    for nom in ('by-id', 'by-path'):
        os.makedirs(materiel + '/dev/serial/' + nom, exist_ok=True)
    e.update(STATION_DEV_DIR=materiel + '/dev', STATION_SYS_DIR=materiel + '/sys',
             STATION_SERIAL_BY_ID=materiel + '/dev/serial/by-id',
             STATION_SERIAL_BY_PATH=materiel + '/dev/serial/by-path')
    return e


def masquer(t):
    t = re.sub(r'\d{4}-\d\d-\d\d[ T]\d\d:\d\d(:\d\d(\.\d+)?)?( UTC|Z)?', '<date>', t)
    t = re.sub(r'\d+ ms\b', 'N ms', t)
    t = re.sub(r'\b\d+(\.\d+)? s\b', 'N s', t)
    t = re.sub(r'"(\w+_ms)":\d+', r'"\1":N', t)
    t = re.sub(r'127\.0\.0\.1:\d+', '127.0.0.1:P', t)
    return t


def arbre(d):
    r = []
    for racine, ds, fs in os.walk(d):
        ds.sort()
        for f in sorted(fs):
            p = os.path.join(racine, f)
            st = os.lstat(p)
            rel = os.path.relpath(p, d)
            if stat.S_ISLNK(st.st_mode):
                r.append((rel, 'lien', os.readlink(p)))
            elif rel.endswith('.jsonl') or rel.endswith('.txt'):
                with open(p, 'rb') as fh:
                    r.append((rel, oct(st.st_mode & 0o777), masquer(fh.read().decode(errors='replace'))))
            else:
                r.append((rel, oct(st.st_mode & 0o777), st.st_size))
    return r


def port_libre():
    t = socket.socket()
    t.bind(('127.0.0.1', 0))
    p = t.getsockname()[1]
    t.close()
    return p


def connecter(port):
    for _ in range(400):
        try:
            return socket.create_connection(('127.0.0.1', port), timeout=5)
        except OSError:
            time.sleep(0.05)
    raise RuntimeError('doublure injoignable')


def doublure_lancer(qui, kind, d, port, args):
    return subprocess.Popen(binaire(qui) + [kind, f'127.0.0.1:{port}'] + args, cwd=d, env=environ(d),
                            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE)


def arreter(p, attente=1.0):
    try:
        p.wait(timeout=attente)
    except subprocess.TimeoutExpired:
        p.terminate()
        p.wait(timeout=60)
    return p.returncode, p.stdout.read().decode(errors='replace'), p.stderr.read().decode(errors='replace')


# ---- Doublures seules ----------------------------------------------------------------------------
def conversation_doublure(nom, kind, fichier, args, conv, adresse=None):
    if SEULS and nom not in SEULS:
        return
    res = {}
    for qui in 'RC':
        d = f'{RACINE}/{qui}/{nom}'
        os.makedirs(d)
        if fichier is not None:
            with open(f'{d}/f.bin', 'wb') as fh:
                fh.write(fichier)
        port = port_libre()
        if adresse is not None:
            p = subprocess.Popen(binaire(qui) + [kind, adresse] + args, cwd=d, env=environ(d),
                                 stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        else:
            p = doublure_lancer(qui, kind, d, port, args)
        recu = []
        if conv:
            c = connecter(port)
            for envoi, attente in conv:
                if envoi in ('ferme', 'rst'):
                    if envoi == 'rst':
                        c.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, b'\x01\x00\x00\x00\x00\x00\x00\x00')
                    c.close()
                    time.sleep(0.3)
                    c = connecter(port)
                    continue
                c.sendall(envoi)
                fin, b = time.time() + attente, b''
                while time.time() < fin:
                    c.settimeout(max(0.01, fin - time.time()))
                    try:
                        x = c.recv(65536)
                    except (socket.timeout, OSError):
                        break
                    if not x:
                        break
                    b += x
                recu.append(b)
            c.close()
        rc, out, err = arreter(p, 1.0 if conv else 30)
        res[qui] = (rc, masquer(out.replace(d, '@D')), masquer(err.replace(d, '@D')), recu, arbre(d))
    for i, what in enumerate(('code', 'sortie', 'erreurs', 'réponses', 'fichiers')):
        comparer(f'{nom} [{what}]', res['R'][i], res['C'][i])


def pkg(product, payload):
    v = bytearray(0xC0)
    v[0:4] = bytes([0xA5, 0xA4, 0xA3, 0xA2])
    v[0x9C:0x9C + len(product)] = product.encode()
    return bytes(v) + payload


def paquet(seq, data):
    data = data + bytes(1024 - len(data))
    p = bytes([0x02, seq & 0xFF, 0xFF - (seq & 0xFF)]) + data
    return p + bytes([(sum(p) - 1) & 0xFF])


def doublures():
    suf = bytes((i * 7 + 3) & 0xFF for i in range(5000))
    S = '--simulate-septentrio'
    conversation_doublure('sim-sept', S, suf, ['f.bin'], [
        (b'lif, Identification\r\n', 0.4),
        (b'LOGIN, bob, x\n', 0.3),
        (b'hello world  \n', 0.3),
        (b'\xff\xfe abc\n   \n\r\n', 0.3),
        (b'exeResetReceiver, Soft, none\n', 0.3),
        (b'exe\n', 0.3),
        (b'exeResetReceiver, Upgrade, none\n', 0.3),
        (suf[:3000], 0.1),
        (suf[3000:], 3.6),
        (b'lif\n', 0.4),
        ('ferme', 0),
        (b'LIF\n', 0.4),
        (b'exeresetreceiver, upgrade\n', 0.3),
        (bytes(5000), 3.6),
        (b'lif\n', 0.4),
        ('rst', 0),
        (b'li', 0.2),
        (b'f\n', 0.4),
    ])
    conversation_doublure('sim-sept-versions', S, b'ab', ['f.bin', '1.0', '2.0', 'en trop'], [
        (b'lif\n', 0.3),
        (b'exeResetReceiver, Upgrade, none\n', 0.2),
        (b'abc', 3.4),
        (b'lif\n', 0.3),
    ])
    conversation_doublure('sim-sept-vide', S, b'', ['f.bin', '1.0', '2.0'], [
        (b'exeResetReceiver, Upgrade, none\nlif\n', 3.6),
    ])
    conversation_doublure('sim-sept-absent', S, None, ['absent.suf'], None)
    conversation_doublure('sim-sept-adresse', S, b'x', ['f.bin'], None, adresse='nulle-part')
    conversation_doublure('sim-sept-port', S, b'x', ['f.bin'], None, adresse='127.0.0.1:x')
    U = '--simulate-unicore'
    payload = bytes((i * 13 + 1) & 0xFF for i in range(1500))
    image = pkg('UM982', payload)
    pk = [paquet(1, image[:1024]), paquet(2, image[1024:])]
    mauvais = bytearray(pk[1])
    mauvais[-1] ^= 0xFF
    conversation_doublure('sim-uni', U, image, ['f.bin'], [
        (b'versiona\r\n', 0.4),
        (b'foo bar\n', 0.3),
        (b'xxT@yy\n\n', 0.3),
        (b'RESET\n', 1.2),
        (b'reset\n', 0.1),
        (b'T@T@T@', 0.4),
        (b'6', 0.6),
        (b'RESET\n', 0.1),
        (b'T@T@', 0.3),
        (b'x2', 0.15),
        (pk[0], 0.15),
        (bytes(mauvais), 0.15),
        (pk[1], 0.15),
        (b'\x04', 0.6),
        (b'zz', 0.2),
        (b'6', 0.6),
        (b'VERSIONA\n', 0.4),
        ('ferme', 0),
        (b'VERSIONA\n', 0.4),
        (b'RESET\n', 0.1),
        (b'T@', 0.3),
        (b'2', 0.15),
        (paquet(1, b'\x00' * 1024), 0.15),
        (b'\x04', 0.6),
        (b'6', 0.6),
        (b'VERSIONA\n', 0.4),
    ])
    conversation_doublure('sim-uni-nak', U, pkg('UM980', b'x'), ['f.bin', 'A', 'B'], [
        (b'RESET\n', 0.1),
        (b'T@', 0.3),
        (b'2', 0.2),
        (b'\x04', 0.6),
        (b'6', 0.6),
        (b'versiona\n', 0.3),
    ])
    conversation_doublure('sim-uni-brut', U, b'pas un paquet', ['f.bin'], [(b'VERSIONA\n', 0.3)])
    conversation_doublure('sim-uni-absent', U, None, ['absent.pkg'], None)


# ---- --upgrade-firmware ----------------------------------------------------------------------------
def mise_a_jour(nom, fichier, contenu, args, doublure=None, stdin=b'', config=False, prep=None):
    """doublure : (option, octets attendus, arguments) ; chaque exécutable parle à la sienne."""
    if SEULS and nom not in SEULS:
        return
    res = {}
    for qui in 'RC':
        d = f'{RACINE}/{qui}/{nom}'
        os.makedirs(d)
        if contenu is not None:
            with open(f'{d}/{fichier}', 'wb') as fh:
                fh.write(contenu)
        if config:
            with open(f'{d}/s.toml', 'w') as fh:
                fh.write(config)
        if prep:
            prep(d)
        sim, port = None, port_libre()
        if doublure:
            kind, attendu, sargs = doublure
            with open(f'{d}/attendu.bin', 'wb') as fh:
                fh.write(attendu)
            sim = doublure_lancer(qui, kind, d, port, ['attendu.bin'] + sargs)
            connecter(port).close()
        a = [x.replace('@D', d).replace('@P', str(port)) for x in args]
        p = subprocess.run(binaire(qui) + ['--config', f'{d}/s.toml', '--upgrade-firmware', fichier] + a, cwd=d,
                           input=stdin, capture_output=True, env=environ(d), timeout=300)
        sout = ''
        if sim:
            _, _, sout = arreter(sim, 0.2)
        os.remove(f'{d}/attendu.bin') if doublure else None
        res[qui] = (p.returncode, masquer(p.stdout.decode(errors='replace').replace(d, '@D')),
                    masquer(p.stderr.decode(errors='replace').replace(d, '@D')), masquer(sout), arbre(d))
    for i, what in enumerate(('code', 'sortie', 'erreurs', 'doublure', 'fichiers')):
        comparer(f'{nom} [{what}]', res['R'][i], res['C'][i])


def mises_a_jour():
    suf = bytes((i * 5 + 9) & 0xFF for i in range(6000))
    S, U = '--simulate-septentrio', '--simulate-unicore'
    T = ['--tcp', '127.0.0.1:@P', '--yes']
    mise_a_jour('up-sept-ok', 'mosaic.SUF', suf, T, (S, suf, []))
    mise_a_jour('up-sept-attendue', 'm.suf', suf, T + ['--expect-version', '4.15.0'], (S, suf, []))
    mise_a_jour('up-sept-autre-version', 'm.suf', suf, T + ['--expect-version', '9.9'], (S, suf, []))
    mise_a_jour('up-sept-refuse', 'm.suf', suf, T, (S, bytes(len(suf)), []))
    mise_a_jour('up-sept-confirme', 'm.suf', suf, ['--tcp', '127.0.0.1:@P'], (S, suf, []), stdin=b' oui \n')
    mise_a_jour('up-sept-non', 'm.suf', suf, ['--tcp', '127.0.0.1:@P'], None, stdin=b'non\n')
    mise_a_jour('up-sept-eof', 'm.suf', suf, ['--tcp', '127.0.0.1:@P'], None, stdin=b'')
    mise_a_jour('up-sept-utf8', 'm.suf', suf, ['--tcp', '127.0.0.1:@P'], None, stdin=b'\xffoui\n')
    mise_a_jour('up-sept-injoignable', 'm.suf', suf, T, None)
    def login(d):
        os.makedirs(f'{d}/secrets', mode=0o700)
        with open(f'{d}/secrets/septentrio-login', 'w') as fh:
            fh.write('admin\nsecret\n')
        os.chmod(f'{d}/secrets/septentrio-login', 0o600)
    mise_a_jour('up-sept-login', 'm.suf', suf, T, (S, suf, []), prep=login)

    def login_faux(d):
        os.makedirs(f'{d}/secrets', mode=0o700)
        with open(f'{d}/secrets/septentrio-login', 'w') as fh:
            fh.write('\n')
        os.chmod(f'{d}/secrets/septentrio-login', 0o600)
    mise_a_jour('up-sept-login-faux', 'm.suf', suf, T, None, prep=login_faux)
    mise_a_jour('up-vide', 'v.suf', b'', T)
    mise_a_jour('up-absent', 'absent.suf', None, T)
    mise_a_jour('up-extension', 'f.bin', b'x', T)
    mise_a_jour('up-sans-extension', '.suf', b'x', T)
    mise_a_jour('up-device-relatif', 'm.suf', suf, ['--device', 'ttyUSB0', '--yes'])
    mise_a_jour('up-deux-devices', 'm.suf', suf, ['--device', '/dev/a', '--device', '/dev/b'])
    mise_a_jour('up-device-et-tcp', 'm.suf', suf, ['--device', '/dev/null', '--tcp', '127.0.0.1:1'])
    mise_a_jour('up-sans-config', 'm.suf', suf, ['--yes'])
    mise_a_jour('up-config-sans-serie', 'm.suf', suf, ['--yes'],
                config='[station]\nname = "E"\n[[pipeline]]\nid = "b"\n[[pipeline.input]]\nkind = "tcp"\n'
                       'address = "127.0.0.1:5015"\n[pipeline.station]\nstation_id = 1\n'
                       'llh = [45.1, 5.7, 312.4]\n')
    mise_a_jour('up-device-absent', 'm.suf', suf, ['--device', '/dev/absent-banc', '--yes'])
    image = pkg('UM980', bytes((i * 3) & 0xFF for i in range(2500)))
    mise_a_jour('up-uni-ok', 'um.pkg', image, T, (U, image, []))
    mise_a_jour('up-uni-build', 'um.pkg', image, T + ['--expect-version', 'R4.10Build20739'], (U, image, []))
    mise_a_jour('up-uni-nombre', 'um.pkg', image, T + ['--expect-version', '20739x'], (U, image, []))
    mise_a_jour('up-uni-autre', 'um.pkg', image, T + ['--expect-version', '11833'], (U, image, []))
    mise_a_jour('up-uni-mauvais', 'um.pkg', image, T + ['--expect-version', 'R4.10Buildx'], None)
    mise_a_jour('up-uni-trop', 'um.pkg', image, T + ['--expect-version', '99999999999999999999999'], None)
    mise_a_jour('up-uni-refuse', 'um.pkg', image, T, (U, pkg('UM980', b'autre'), []))
    mise_a_jour('up-uni-entete', 'x.PKG', b'abc', T)


# ---- --launcher-guard --------------------------------------------------------------------------------
SCRIPT = '''echo "arguments : $*" > "$BANC/sortie.txt"
for n in $3 $4 $5 $7 $9; do
  if [ "$n" != "-" ]; then
    echo "fd $n : $(readlink /proc/$$/fd/$n | sed "s|$BANC|@D|")" >> "$BANC/sortie.txt"
  fi
done
exit 3
'''


def gardien(nom, prep, args=('script.sh', 'binaire', 'reste'), base=None):
    if SEULS and nom not in SEULS:
        return
    res = {}
    for qui in 'RC':
        d = f'{RACINE}/{qui}/{nom}'
        os.makedirs(d)
        with open(f'{d}/script.sh', 'w') as fh:
            fh.write(SCRIPT)
        if prep:
            prep(d)
        e = environ(d)
        e['BANC'] = d
        e['STATION_BASE_DIR'] = base if isinstance(base, str) else f'{d}/base'
        a = [x.replace('@D', d) for x in args]
        p = subprocess.run(binaire(qui) + ['--launcher-guard'] + a, cwd=d, capture_output=True, env=e, timeout=60)
        out = p.stdout.decode(errors='replace').replace(d, '@D')
        err = p.stderr.decode(errors='replace').replace(d, '@D')
        res[qui] = (p.returncode, out, err, [(x[0], x[1], x[2].replace(d, '@D') if isinstance(x[2], str) else x[2])
                                             for x in arbre(d)])
    for i, what in enumerate(('code', 'sortie', 'erreurs', 'fichiers')):
        comparer(f'{nom} [{what}]', res['R'][i], res['C'][i])


def version(d, nom, binaire_mode=0o755, lien='current'):
    os.makedirs(f'{d}/base/bin/{nom}', exist_ok=True)
    if binaire_mode is not None:
        with open(f'{d}/base/bin/{nom}/rtkc-station', 'w') as fh:
            fh.write('#!/bin/sh\n')
        os.chmod(f'{d}/base/bin/{nom}/rtkc-station', binaire_mode)
    if lien:
        os.symlink(nom, f'{d}/base/bin/{lien}')


def gardiens():
    gardien('lg-vide', None)
    gardien('lg-deux', lambda d: (version(d, '1.2.3'), version(d, '1.2.2', lien='previous')))
    gardien('lg-non-executable', lambda d: version(d, '1.0.0', binaire_mode=0o644))
    gardien('lg-sans-binaire', lambda d: version(d, '1.0.0', binaire_mode=None))
    gardien('lg-systeme', lambda d: version(d, 'system'))
    gardien('lg-hors-dossier', lambda d: (os.makedirs(f'{d}/base/bin'), os.symlink('../x', f'{d}/base/bin/current')))
    gardien('lg-nom-faux', lambda d: (os.makedirs(f'{d}/base/bin'), os.symlink('pas une version',
                                                                               f'{d}/base/bin/current')))
    gardien('lg-lien-absent', lambda d: (os.makedirs(f'{d}/base/bin'), os.symlink('9.9.9', f'{d}/base/bin/previous')))
    gardien('lg-pas-lien', lambda d: (os.makedirs(f'{d}/base/bin/current')))

    def lien_binaire(d):
        version(d, '2.0.0', binaire_mode=None)
        os.symlink('/bin/true', f'{d}/base/bin/2.0.0/rtkc-station')
    gardien('lg-binaire-lien', lien_binaire)

    def deux_liens(d):
        version(d, '2.0.0')
        os.link(f'{d}/base/bin/2.0.0/rtkc-station', f'{d}/autre')
    gardien('lg-binaire-deux-liens', deux_liens)

    def verrou_public(d):
        os.makedirs(f'{d}/base/bin')
        with open(f'{d}/base/bin/.update.lock', 'w'):
            pass
        os.chmod(f'{d}/base/bin/.update.lock', 0o644)
    gardien('lg-verrou-public', verrou_public)
    gardien('lg-historique', lambda d: os.makedirs(f'{d}/base/bin/history'))
    gardien('lg-historique-fichier', lambda d: (os.makedirs(f'{d}/base/bin'),
                                                open(f'{d}/base/bin/history', 'w').close()))
    gardien('lg-un-argument', None, args=('script.sh',))
    gardien('lg-sans-argument', None, args=())
    gardien('lg-script-absent', None, args=('absent.sh', 'b'))
    gardien('lg-base-fichier', lambda d: open(f'{d}/base', 'w').close())
    gardien('lg-base-relative', None, args=('script.sh', 'b', '--x', ''), base='base')


# ---- Chien de garde au premier démarrage (setup.rs : `WatchdogKeepalive::start`) ---------------------------
def battement(nom, avec_socket=True, abstrait=False):
    if SEULS and nom not in SEULS:
        return
    res = {}
    for qui in 'RC':
        d = f'{RACINE}/{qui}/{nom}'
        os.makedirs(d)
        e = environ(d)
        e.pop('NOTIFY_SOCKET', None)
        e.pop('WATCHDOG_USEC', None)
        port = port_libre()
        e['STATION_LISTEN'] = f'127.0.0.1:{port}'
        e['STATION_BASE_DIR'] = d + '.etat'
        os.makedirs(e['STATION_BASE_DIR'])
        s = None
        if avec_socket:
            s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
            if abstrait:
                s.bind(f'\0sclfw-{os.getpid()}-{qui}')
                e['NOTIFY_SOCKET'] = f'@sclfw-{os.getpid()}-{qui}'
            else:
                s.bind(f'{d}/notify')
                e['NOTIFY_SOCKET'] = f'{d}/notify'
            e['WATCHDOG_USEC'] = '120000000'
            s.settimeout(0.2)
        p = subprocess.Popen(binaire(qui) + ['--config', f'{d}/s.toml'], cwd=d, env=e, stdin=subprocess.DEVNULL,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        connecter(port).close()
        recu, fin = [], time.time() + 1.5
        while s and time.time() < fin:
            try:
                recu.append(s.recv(4096))
            except socket.timeout:
                pass
        p.terminate()
        p.wait(timeout=60)
        if s:
            s.close()
            if not abstrait:
                os.remove(f'{d}/notify')
        fichiers = arbre(d)
        if (qui == 'C' and not JUGE.geler) or (qui == 'R' and not JUGE.rust_place_r):
            # Vérifier les octets et les droits avant de comparer les autres fichiers à la référence.
            with JUGE.controles('accueil sans assistant'):
                for nom_fichier, attendu in (
                        ('demarrage.json', b'{"masque":false}\n'),
                        ('s.toml', f'version = 1\n[station]\nauto_receivers = true\n[api]\nlisten = "127.0.0.1:{port}"\n'.encode())):
                    with open(os.path.join(d, nom_fichier), 'rb') as f:
                        comparer(f'{nom} [{nom_fichier}]', (0o600, attendu),
                                 (os.fstat(f.fileno()).st_mode & 0o777, f.read()))
        res[qui] = (p.returncode, recu, fichiers)
    for i, what in enumerate(('code', 'datagrammes', 'fichiers')):
        JUGE.ecart('accueil sans assistant', lambda r, c, cmp, w=what: demarrage(nom, w, r, c, cmp, avec_socket),
                   f'{nom} [{what}]', res['R'][i], res['C'][i], comparer)


def demarrage(nom, what, r, c, cmp, avec_socket):
    """Le service normal termine proprement et notifie aussi l'état et la disponibilité."""
    if what == 'code':
        cmp(f'{nom} [arrêt du premier service]', (-15, 0), (r, c))
        return 0, c
    if what == 'datagrammes':
        if not avec_socket:
            return r, c
        statuts = [d for d in c if d.startswith(b'STATUS=')]
        cmp(f'{nom} [prêt et état du service]', (1, 1, True),
            (c.count(b'READY=1'), len(statuts), all(d.startswith('STATUS=0 chaîne(s), '.encode()) for d in statuts)))
        cmp(f'{nom} [code communiqué au gestionnaire]', [b'EXIT_STATUS=0'],
            [d for d in c if d.startswith(b'EXIT_STATUS=')])
        return r, [d for d in c if d not in (b'READY=1', b'EXIT_STATUS=0') and not d.startswith(b'STATUS=')]
    return r, [x for x in c if x[0] not in ('demarrage.json', 's.toml')]


def battements():
    battement('wd-socket')
    battement('wd-abstrait', abstrait=True)
    battement('wd-sans-socket', avec_socket=False)


def main():
    if os.path.exists(RACINE):
        shutil.rmtree(RACINE)
    os.makedirs(RACINE)
    doublures()
    mises_a_jour()
    gardiens()
    battements()
    COMPTE['ecarts'] += JUGE.fin(COMPTE['ecarts'])
    print(f"banc firmware : {COMPTE['comparaisons']} comparaisons, {COMPTE['ecarts']} écarts")
    shutil.rmtree(RACINE, ignore_errors=True)
    sys.exit(1 if COMPTE['ecarts'] else 0)


JUGE = charger_gel().juge('cli-firmware', globals())
main()

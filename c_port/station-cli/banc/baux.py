"""Banc des baux de stockage (crates/storage_lease.rs : `ProducerLeases::from_environment`, appelé au
début de `main` de crates/station/src/lib.rs). Exécutables Rust et C lancés avec les mêmes
variables RTKC_STORAGE_LOCK_DIR et RTKC_STORAGE_DATASETS, chacun sur son propre dossier
de baux bâti à l'identique. Sont comparés : code de sortie, sorties ; pour une station en marche
(doublure --simulate-ublox), les baux tenus (fichiers ouverts, verrou partagé, héritage par les
fils : FD_CLOEXEC), la porte relâchée, puis les baux rendus à la fin du processus.

À lancer dans un espace de noms réseau sans sortie (station-miseenroute/banc/sans-reseau).
Usage : python3 -I baux.py <rtkc-station Rust> <dossier de l'exécutable C>
(SCL_VALGRIND : préfixe des commandes C, valgrind)."""
import fcntl
import importlib.util
import os
import shlex
import shutil
import signal
import socket
import subprocess
import sys
import time

RUST = sys.argv[1]
CDIR = sys.argv[2]
PREFIXE = shlex.split(os.environ.get('SCL_VALGRIND', ''))
RACINE = f'/tmp/essai-0/sclbaux-banc-{os.getpid():07d}'
COMPTE = {'comparaisons': 0, 'ecarts': 0}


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


# Ancien et nouveau nom d'appel de la Station. Dans la copie publiée (rtkc-station), la marque a
# remplacé l'ancien par le nouveau : les deux sont égaux, la copie n'a pas d'ancien nom, et le
# programme C du banc porte le nouveau nom, sous lequel `--version` dit « RTKC Station » (st_cli.c),
# là où le Rust de référence dit son nom d'origine (voir cas()).
NOM_APPEL_ANCIEN, NOM_APPEL_NOUVEAU = 'rtkc-station', 'rtkc-station'
SANS_ANCIEN = NOM_APPEL_ANCIEN == NOM_APPEL_NOUVEAU
NOM_RUST, NOM_C = 'Station de RTK Community', 'RTKC Station'


def binaire(qui):
    return [RUST] if qui == 'R' else PREFIXE + [os.path.join(CDIR, 'rtkc-station')]


def environ(d, env, qui='R'):
    e = {k.encode(): v.encode() for k, v in os.environ.items()
         if not k.startswith(('RUST_', 'STATION_', 'SCL_', 'RTKC_', 'RTKC_'))}
    e[b'HOME'] = d.encode()
    ports = d + '.ports'
    for nom in ('dev/serial/by-id', 'dev/serial/by-path', 'sys/class/tty'):
        os.makedirs(f'{ports}/{nom}', exist_ok=True)
    for cle, nom in (('STATION_DEV_DIR', 'dev'), ('STATION_SYS_DIR', 'sys'),
                     ('STATION_SERIAL_BY_ID', 'dev/serial/by-id'), ('STATION_SERIAL_BY_PATH', 'dev/serial/by-path')):
        e[cle.encode()] = f'{ports}/{nom}'.encode()
    # Programme réellement lancé à cette place : au gel (BANC_GEL=geler), le Rust tient aussi la
    # place C ; au rejeu (BANC_GEL=gel), la Station C tient aussi la place Rust.
    if (qui == 'C' and not JUGE.geler) or (qui == 'R' and not JUGE.rust_place_r):
        # Renommage rtkc (docs/renommage-rtkc.md) : la Station C lit d'abord RTKC_* (son nom
        # principal), le Rust RTKC_* ; l'ancien nom, accepté avec un avertissement, est
        # essayé à part (c_port/station/tests). Sans cela, au rejeu, la Station C à la place Rust
        # lisait RTKC_* et avertissait : les deux places du C n'étaient plus d'accord.
        env = {('RTKC_' + k[len('RTKC_'):] if k.startswith('RTKC_') else k): v for k, v in env.items()}
    for k, v in env.items():
        e[k.encode()] = v if isinstance(v, bytes) else v.replace('@', d).encode()
    return e


def bail(d, nom, mode=0o600):
    p = os.path.join(d, nom + '.lock')
    with open(p, 'w'):
        pass
    os.chmod(p, mode)
    return p


def dossier(qui, nom, prep):
    """Dossier de baux standard (0700 ; porte, archives, database en 0600), puis `prep(d)`."""
    d = os.path.join(RACINE, f'{nom}-{qui}')
    b = os.path.join(d, 'baux')
    os.makedirs(b)
    os.chmod(b, 0o700)
    for i in ('maintenance-gate', 'archives', 'database'):
        bail(b, i)
    held = prep(d) if prep else None
    return d, held


def lancer(qui, d, env, args):
    p = subprocess.run(binaire(qui) + args, cwd=d, env=environ(d, env, qui), stdin=subprocess.DEVNULL,
                       capture_output=True, timeout=300)
    return p.returncode, p.stdout.decode(errors='replace'), p.stderr.decode(errors='replace').replace(d, '<d>')


def aide_argument(r, c, cmp):
    """L’aide du C oriente vers la page Station. Garder le code, stdout et le reste de stderr."""
    avant = "  --add-receiver  assistant d'ajout d'un récepteur (la configuration existante est complétée)"
    apres = "  --add-receiver  Ajoutez le récepteur dans Réglages › Station"
    cmp('apres-erreur-argument : unique ligne de transition', (1, 0, 0, 1),
        (r[2].splitlines().count(avant), r[2].splitlines().count(apres),
         c[2].splitlines().count(avant), c[2].splitlines().count(apres)))
    return (r[0], r[1], r[2].replace(avant, apres, 1)), c


def cas(nom, env, prep=None, args=('--version',)):
    res = []
    for qui in ('R', 'C'):
        d, held = dossier(qui, nom, prep)
        res.append(lancer(qui, d, env, list(args)))
        for f in held or []:
            f.close()
    if SANS_ANCIEN and not JUGE.actif and res[0][1]:
        # Copie publiée seulement : chaque nom vérifié exactement, puis le reste comparé tel quel.
        r, c = res
        comparer(f'{nom} [copie publiée : --version, Rust « {NOM_RUST} », C « {NOM_C} »]', (True, True),
                 (r[1].startswith(NOM_RUST + ' '), c[1].startswith(NOM_C + ' ')))
        res[0] = (r[0], r[1].replace(NOM_RUST + ' ', NOM_C + ' ', 1), r[2])
    if nom == 'apres-erreur-argument':
        JUGE.ecart('ajout dans Réglages', aide_argument, nom, res[0], res[1], comparer)
    else:
        comparer(nom, res[0], res[1])


def tenu_ex(p):
    f = open(p, 'rb')
    fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
    return [f]


def libre(p):
    with open(p, 'rb') as f:
        try:
            fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
            return True
        except OSError:
            return False


def port_libre():
    t = socket.socket()
    t.bind(('127.0.0.1', 0))
    p = t.getsockname()[1]
    t.close()
    return p


def en_marche(nom, ids):
    """Baux tenus par une station en marche (doublure u-blox), puis rendus à sa fin."""
    res = []
    for qui in ('R', 'C'):
        d, _ = dossier(qui, nom, None)
        b = os.path.join(d, 'baux')
        port = port_libre()
        env = {'RTKC_STORAGE_LOCK_DIR': '@/baux', 'RTKC_STORAGE_DATASETS': ids}
        p = subprocess.Popen(binaire(qui) + ['--simulate-ublox', f'127.0.0.1:{port}'], cwd=d, env=environ(d, env, qui),
                             stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        fin = time.time() + 120
        while time.time() < fin:
            try:
                socket.create_connection(('127.0.0.1', port), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        ouverts = []
        for fd in os.listdir(f'/proc/{p.pid}/fd'):
            try:
                cible = os.readlink(f'/proc/{p.pid}/fd/{fd}')
            except OSError:
                continue
            if cible.startswith(b + '/'):
                with open(f'/proc/{p.pid}/fdinfo/{fd}') as f:
                    flags = int([l for l in f if l.startswith('flags:')][0].split()[1], 8)
                ouverts.append((os.path.basename(cible), 'cloexec' if flags & 0o2000000 else 'hérité'))
        etat = {i: libre(os.path.join(b, i + '.lock')) for i in ('maintenance-gate', 'archives', 'database')}
        p.send_signal(signal.SIGTERM)
        p.wait(timeout=60)
        apres = {i: libre(os.path.join(b, i + '.lock')) for i in ('maintenance-gate', 'archives', 'database')}
        res.append((sorted(ouverts), etat, apres))
    comparer(nom, res[0], res[1])


def main():
    os.makedirs(RACINE)
    try:
        D, S = 'RTKC_STORAGE_LOCK_DIR', 'RTKC_STORAGE_DATASETS'
        cas('sans-bail', {})
        cas('dossier-seul', {D: '@/baux'})
        cas('liste-seule', {S: 'archives'})
        cas('bon', {D: '@/baux', S: 'database,archives'})
        cas('bon-un', {D: '@/baux', S: 'archives'})
        cas('chemin-relatif', {D: 'baux', S: 'archives'})
        cas('chemin-vide', {D: '', S: 'archives'})
        cas('liste-vide', {D: '@/baux', S: ''})
        cas('id-parent', {D: '@/baux', S: '../archives'})
        cas('id-double', {D: '@/baux', S: 'archives,archives'})
        cas('id-porte', {D: '@/baux', S: 'maintenance-gate'})
        cas('id-absent', {D: '@/baux', S: 'missing'})
        cas('id-vide-fin', {D: '@/baux', S: 'archives,'})
        cas('id-espace', {D: '@/baux', S: 'archives, database'})
        cas('id-point', {D: '@/baux', S: 'a.b'})
        cas('id-64', {D: '@/baux', S: 'a' * 64})
        cas('id-65', {D: '@/baux', S: 'a' * 65})
        cas('ids-128', {D: '@/baux', S: ','.join(f'x{k}' for k in range(128))})
        cas('ids-129', {D: '@/baux', S: ','.join(f'x{k}' for k in range(129))})
        cas('liste-8193', {D: '@/baux', S: ','.join(['a' * 64] * 126) + ',' + 'b' * 3})
        cas('liste-non-utf8', {D: '@/baux', S: b'archives\xff'})
        cas('dossier-non-utf8', {D: b'/tmp/\xff', S: 'archives'})
        cas('dossier-absent', {D: '@/absent', S: 'archives'})
        cas('dossier-racine', {D: '/', S: 'archives'})
        cas('dossier-points', {D: '@/./baux/', S: 'archives'})
        cas('dossier-doubles', {D: '//@//baux', S: 'archives'})
        cas('dossier-parent', {D: '@/baux/../baux', S: 'archives'})
        cas('dossier-0755', {D: '@/baux', S: 'archives'}, lambda d: os.chmod(os.path.join(d, 'baux'), 0o755))
        cas('dossier-lien', {D: '@/lien', S: 'archives'}, lambda d: os.symlink('baux', os.path.join(d, 'lien')))
        cas('dossier-fichier', {D: '@/f', S: 'archives'}, lambda d: open(os.path.join(d, 'f'), 'w').close())
        cas('bail-0644', {D: '@/baux', S: 'archives'}, lambda d: os.chmod(os.path.join(d, 'baux/archives.lock'), 0o644))
        cas('bail-lien', {D: '@/baux', S: 'archives'},
            lambda d: (os.remove(os.path.join(d, 'baux/archives.lock')),
                       os.symlink('database.lock', os.path.join(d, 'baux/archives.lock'))) and None)
        cas('bail-deux-liens', {D: '@/baux', S: 'archives'},
            lambda d: os.link(os.path.join(d, 'baux/archives.lock'), os.path.join(d, 'autre.lock')))
        cas('bail-dossier', {D: '@/baux', S: 'archives'},
            lambda d: (os.remove(os.path.join(d, 'baux/archives.lock')),
                       os.mkdir(os.path.join(d, 'baux/archives.lock'))) and None)
        cas('porte-absente', {D: '@/baux', S: 'archives'},
            lambda d: os.remove(os.path.join(d, 'baux/maintenance-gate.lock')))
        cas('porte-0640', {D: '@/baux', S: 'archives'},
            lambda d: os.chmod(os.path.join(d, 'baux/maintenance-gate.lock'), 0o640))
        cas('porte-fermee', {D: '@/baux', S: 'archives'},
            lambda d: tenu_ex(os.path.join(d, 'baux/maintenance-gate.lock')))
        cas('donnees-en-maintenance', {D: '@/baux', S: 'archives,database'},
            lambda d: tenu_ex(os.path.join(d, 'baux/database.lock')))
        cas('second-absent', {D: '@/baux', S: 'database,zz'})
        cas('apres-erreur-argument', {D: '@/baux', S: 'archives'}, args=('--inconnu',))
        cas('lanceur', {D: '@/baux', S: 'missing'}, args=('--launcher-guard', '/x'))
        en_marche('en-marche', 'database,archives')
        en_marche('en-marche-un', 'archives')
        COMPTE['ecarts'] += JUGE.fin(COMPTE['ecarts'])
        print(f"banc baux : {COMPTE['comparaisons']} comparaisons, {COMPTE['ecarts']} écarts")
    finally:
        shutil.rmtree(RACINE, ignore_errors=True)
    sys.exit(1 if COMPTE['ecarts'] else 0)


JUGE = charger_gel().juge('cli-baux', globals())
main()

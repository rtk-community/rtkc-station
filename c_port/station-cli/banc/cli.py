"""Banc de l'exécutable de la Station (lot A, tranche 2, point 7). Les exécutables Rust et C sont
lancés chacun dans son propre dossier, avec les mêmes arguments, la même entrée standard, les mêmes
fichiers et leurs propres faux serveurs sur 127.0.0.1. Sont comparés : code de sortie, sortie
standard, sortie d'erreur, lignes du journal (niveau, cible, message ; le Rust les écrit sur la
sortie standard avec l'heure, le C sur la sortie d'erreur), fichiers écrits et leurs droits,
réponses HTTP de l'assistant (statut, en-têtes utiles, corps), requêtes reçues par les faux
serveurs (hub d'appairage HTTPS : ligne, en-têtes, corps, signature vérifiée ; caster NTRIP).
L'assistant du Rust s'ouvre avec un code écrit dans le journal, celui du C par la connexion habituelle
(« admin » sur une Station neuve) : écart voulu, voir acces_*.
Masqués (forme vérifiée) : dates, code de mise en route, empreintes de mot de passe et de sessions, clés age et clés d'appairage tirées au
hasard, numéros de processus et chiffres des noms de copies, ports.

À lancer dans un espace de noms réseau sans sortie (station-miseenroute/banc/sans-reseau).
Usage : python3 -I cli.py <rtkc-station Rust> <dossier de l'exécutable C>
(SCL_VALGRIND : préfixe des commandes C, valgrind)."""
import base64
import hashlib
import importlib.util
import itertools
import json
import os
import re
import shlex
import shutil
import socket
import ssl
import stat
import subprocess
import sys
import threading
import time
import http.client

RUST = sys.argv[1]
CDIR = sys.argv[2]
RUSTDIR = os.path.dirname(RUST)
PREFIXE = shlex.split(os.environ.get('SCL_VALGRIND', ''))
if PREFIXE:
    PREFIXE[0] = shutil.which(PREFIXE[0]) or PREFIXE[0]  # PATH restreint (faux systemctl)
RACINE = f'/tmp/essai-0/scl-banc-{os.getpid():07d}'
COMPTE = {'comparaisons': 0, 'ecarts': 0}
SEULS = [s for s in os.environ.get('SCL_SCENARIOS', '').split(',') if s]
ANSI = re.compile(r'\x1b\[[0-9;]*m')
LOGR = re.compile(r'^\S+Z\s+(TRACE|DEBUG|INFO|WARN|ERROR) ([^:]+(?:::[^:]+)*): (.*)$')
LOGC = re.compile(r'^\s*(TRACE|DEBUG|INFO|WARN|ERROR) ([^: ]+(?:::[^: ]+)*): (.*)$')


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
# programme C du banc porte le nouveau nom (voir version_sans_ancien).
NOM_APPEL_ANCIEN, NOM_APPEL_NOUVEAU = 'rtkc-station', 'rtkc-station'
SANS_ANCIEN = NOM_APPEL_ANCIEN == NOM_APPEL_NOUVEAU


def binaire(qui, master=False):
    n = 'rtkc-station-master' if master else 'rtkc-station'
    return [os.path.join(RUSTDIR, n)] if qui == 'R' else PREFIXE + [os.path.join(CDIR, n)]


def masquer(t):
    t = re.sub(r'AGE-SECRET-KEY-1[0-9A-Z]+', 'AGE-SECRET-KEY-1…', t)
    t = re.sub(r'age1[0-9a-z]{58}', 'age1…', t)
    t = re.sub(r'\d{4}-\d\d-\d\d[ T]\d\d:\d\d(:\d\d(\.\d+)?)?( UTC|Z)?', '<date>', t)
    t = re.sub(r'\d{8}T\d{6}Z', '<date>', t)
    t = re.sub(r'code [A-Z2-9]{5}-[A-Z2-9]{5}', 'code <code>', t)
    t = re.sub(r'127\.0\.0\.1:\d+', '127.0.0.1:<port>', t)
    t = re.sub(r'scl-banc-\d+/[RC]/', 'scl-banc/<qui>/', t)
    t = re.sub(r'\.toml\.\d+\.bak', '.toml.<pid>.bak', t)
    t = re.sub(r'machine>:\d+(?=\s)', 'machine>:<port>', t)
    t = re.sub(r'pbkdf2-sha256\$\d+\$[A-Za-z0-9+/]{22,}={0,2}\$[A-Za-z0-9+/]{43}=', '<empreinte>', t)
    t = re.sub(r'\(appareil [0-9a-f]{12}\)', '(appareil <id>)', t)
    t = re.sub(r'(Failed to deserialize the JSON body into the target type):.*', r'\1', t)
    t = re.sub(r'"pkcs8":"[^"]*"', '"pkcs8":"…"', t)
    t = re.sub(r'pairing-[0-9a-f]{32}', 'pairing-<id>', t)
    t = re.sub(r'"(at_utc|next_utc)":\s*"[^"]*"', r'"\1": "…"', t)
    return t


def journaux(out, err):
    """Sépare les lignes du journal (niveau, cible, message) du reste."""
    logs, o2, e2 = [], [], []
    for l in ANSI.sub('', out).split('\n'):
        m = LOGR.match(l)
        if m:
            logs.append(m.groups())
        else:
            o2.append(l)
    for l in err.split('\n'):
        m = LOGC.match(l)
        if m and not l.startswith('Error'):
            logs.append(m.groups())
        else:
            e2.append(l)
    return logs, '\n'.join(o2), '\n'.join(e2)


def arbre(d):
    """Fichiers d'un dossier : chemin, type, droits, contenu masqué."""
    r = []
    for base, dirs, files in os.walk(d):
        dirs.sort()
        for n in sorted(dirs + files):
            p = os.path.join(base, n)
            st = os.lstat(p)
            rel = re.sub(r'\.toml\.\d+\.bak', '.toml.<pid>.bak', os.path.relpath(p, d))
            rel = re.sub(r'[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}', '<uuid>', rel)
            rel = re.sub(r'[0-9a-f]{32}', '<id>', rel)
            rel = re.sub(r'\d{6,}', 'N', rel)
            if stat.S_ISDIR(st.st_mode):
                r.append((rel, 'd', oct(st.st_mode & 0o7777)))
            elif stat.S_ISLNK(st.st_mode):
                r.append((rel, 'l', os.readlink(p)))
            else:
                with open(p, 'rb') as f:
                    b = f.read()
                if rel.endswith('.age'):
                    b = b'<archive age %d>' % (len(b) > 0)
                if rel.endswith('secrets/sessions.json') and isinstance(json.loads(b).get('sessions'), list):
                    b = b'<sessions>'  # propre au C, tiré au hasard à chaque connexion
                try:
                    c = masquer(b.decode())
                    # Sauvegarde de la configuration d'un récepteur : elle nomme le pseudo-terminal du
                    # banc, dont le numéro dépend de ce qui tourne sur la machine au même moment.
                    c = re.sub(r'/dev/pts/\d+', '/dev/pts/<n>', c)
                except UnicodeDecodeError:
                    c = b.hex()
                r.append((rel, 'f', oct(st.st_mode & 0o7777), c))
    return sorted(r)


def lancer(qui, args, d, stdin=b'', env=None, master=False, timeout=60):
    e = {k: v for k, v in os.environ.items() if not k.startswith(('RUST_', 'STATION_', 'SCL_'))}
    ports_fictifs(e, d)
    e.update(env or {})
    e['HOME'] = d
    p = subprocess.run(binaire(qui, master) + args, cwd=d, input=stdin, capture_output=True, env=e, timeout=timeout)
    return p.returncode, p.stdout.decode(errors='replace'), p.stderr.decode(errors='replace')


def nom_unique(v):
    """Écart voulu du programme unique (« un seul nom », docs/exploitation/station-unique.md) :
    le programme C n'a qu'un nom là où le Rust Master affiche « Station de RTK Community Master » (ramené
    ici à « Station de RTK Community », puis au nom servi par nom_servi), sauf `--version` sous le nom rtkc-station-master (compatibilité des mises à
    jour, décision D3 : scénario version-master comparé tel quel). Appliqué au Rust Master
    seulement, avant de comparer."""
    if isinstance(v, str):
        return v.replace('Station de RTK Community Master', 'Station de RTK Community')
    if isinstance(v, bytes):
        return v.replace('Station de RTK Community Master'.encode(), 'Station de RTK Community'.encode())
    if isinstance(v, tuple):
        return tuple(nom_unique(x) for x in v)
    if isinstance(v, list):
        return [nom_unique(x) for x in v]
    return v


# Nom servi (règle du 17/12/2026) : le programme unique dit « RTKC Station » là où le Rust dit
# « Station de RTK Community » (après nom_unique pour une Master), dans ces phrases seulement : sortie de
# --check, journal et réponse « edition_name » de l'assistant, commentaire écrit par l'assistant en tête
# de station.toml, commentaire en tête de la reprise de RTKBase et son message sur str2str (décision du
# 17/12/2026 : tout renommer). Seul endroit de ce banc où l'écart est admis ; ailleurs (--version et -V,
# décision D3) le nom est comparé tel quel. L'ancienne page de l'assistant n'est plus servie par le C :
# voir page_assistant.
NOM_RUST, NOM_C = 'Station de RTK Community', 'RTKC Station'
PHRASES = [(f.format(NOM_RUST), f.format(NOM_C)) for f in (
    'configuration valide pour {}\n', '{} : aucune configuration (', "{} : ajout d'un récepteur (", '"edition_name":"{}"',
    "# Écrit par l'assistant de mise en route de {} le ", '# {} — repris de RTKBase (settings.conf).\n',
    'converti en RTCM par str2str ; {} lit du RTCM 3')]


def compter(v, t):
    if isinstance(v, str):
        return v.count(t)
    if isinstance(v, bytes):
        return v.count(t.encode())
    if isinstance(v, (tuple, list)):
        return sum(compter(x, t) for x in v)
    return 0


def remplacer(v, a, b):
    if isinstance(v, str):
        return v.replace(a, b)
    if isinstance(v, bytes):
        return v.replace(a.encode(), b.encode())
    if isinstance(v, tuple):
        return tuple(remplacer(x, a, b) for x in v)
    if isinstance(v, list):
        return [remplacer(x, a, b) for x in v]
    return v


def nom_servi(nom, r, c, cmp=None):
    """Pour chaque phrase dite par le Rust : vérifie que le Rust la dit avec l'ancien nom (jamais avec
    le nouveau) et le C avec le nouveau, autant de fois (jamais avec l'ancien), puis rend le Rust avec
    la phrase du C, pour comparer tout le reste tel quel. Rien n'est changé pour une phrase absente."""
    cmp = cmp or comparer
    for vieux, neuf in PHRASES:
        n = compter(r, vieux)
        if not n:
            continue
        cmp(f'{nom} [nom servi « {neuf.strip()} » : Rust ancien, C nouveau, autant de fois]', (n, 0, n, 0),
            (n, compter(r, neuf), compter(c, neuf), compter(c, vieux)))
        r = remplacer(r, vieux, neuf)
    return r


def servi(nom, res):
    """Écart voulu du nom servi dans un scénario (res : 'R' et 'C') ; rend la fonction qui compare ses
    points. Rust contre C : nom_servi() appliqué au relevé entier du Rust, comme avant. Banc figé
    (tools/banc_gel.py) : chaque point passe par JUGE.ecart, qui au rejeu applique nom_servi() au
    relevé du Rust de la référence et au C, point par point (contrôles jugés en direct), et au gel
    laisse le Rust tel quel."""
    if not JUGE.actif:
        res['R'] = nom_servi(nom, res['R'], res['C'])
        return comparer

    def cmp_n(point, a, b):
        JUGE.ecart('nom servi', lambda r, c, cmp: (nom_servi(point, r, c, cmp), c), point, a, b, comparer)
    return cmp_n


def essai_nom_servi():
    """L'outil de l'écart : un vrai couple ramené à l'égalité ; contre-épreuves en écart (C qui garde
    l'ancien nom, C qui perd une phrase, C qui change autre chose) ; le nom hors des phrases (--version,
    ancienne page) n'est pas touché."""
    r = (0, 'c.toml : configuration valide pour Station de RTK Community\n', '', [('INFO', 's', 'Station de RTK Community : aucune configuration (x)')], [])

    def essai(r, c):
        vus = []
        rr = nom_servi('essai', r, c, lambda _n, a, b: vus.append(a != b))
        return any(vus) or rr != c
    neuf = remplacer(r, NOM_RUST, NOM_C)
    v = (0, 'Station de RTK Community 0.1.0\n', '', [], [])
    with JUGE.auto_essai('nom_servi'):
        comparer('essai nom_servi : vrai couple, ancien nom, une phrase de moins, autre chose, --version, --version changé',
                 (False, True, True, True, False, True),
                 (essai(r, neuf), essai(r, r), essai(r, neuf[:3] + ([('INFO', 's', 'Station : aucune configuration (x)')],) + neuf[4:]),
                  essai(r, neuf[:2] + ('!',) + neuf[3:]), essai(v, v), essai(v, remplacer(v, NOM_RUST, NOM_C))))


def version_sans_ancien(nom, r, c):
    """Copie publiée seulement (SANS_ANCIEN) : le programme C du banc s'appelle rtkc-station, et sous
    ce nom `--version` dit « RTKC Station » (st_cli.c ; la compatibilité D3 ne vaut que pour les
    anciens noms, absents de la copie), là où le Rust de référence dit son nom d'origine. Vérifie
    exactement ces deux débuts de sortie, puis rend le Rust avec le nom du C pour comparer le reste
    (numéro de version, code, erreurs, journal, fichiers) tel quel."""
    comparer(f'{nom} [copie publiée : --version, Rust « {NOM_RUST} », C « {NOM_C} »]', (True, True),
             (r[1].startswith(NOM_RUST + ' '), c[1].startswith(NOM_C + ' ')))
    return (r[0], r[1].replace(NOM_RUST + ' ', NOM_C + ' ', 1)) + tuple(r[2:])


def aide_ajout(r, c, cmp):
    """Tout le texte de l'aide reste comparé après vérification de la seule ligne modifiée."""
    avant = "  --add-receiver  assistant d'ajout d'un récepteur (la configuration existante est complétée)"
    apres = "  --add-receiver  Ajoutez le récepteur dans Réglages › Station"
    cmp('aide de la commande de transition', (1, 0, 0, 1),
        (r.splitlines().count(avant), r.splitlines().count(apres), c.splitlines().count(avant), c.splitlines().count(apres)))
    return r.replace(avant, apres), c


def relance_conteneur(r, c, cmp):
    """Le C ajoute une seule ligne, à la fin : la commande de relance avec Docker. Tout le reste est comparé."""
    ligne = "dans un conteneur : docker restart <conteneur>, depuis l'hôte\n"
    cmp('ligne pour un conteneur', (0, 1, True), (r.count(ligne), c.count(ligne), c.endswith(ligne)))
    return r, c.removesuffix(ligne)


def adresse_refusee(r, c, cmp):
    cmp('adresse refusée par le Rust', True, 'invalid socket address' in r)
    return "Error: STATION_LISTEN : adresse d'écoute invalide, IP et port attendus\n", c


def scenario(nom, args, prep=None, stdin=b'', env=None, master=False, tete=False):
    if SEULS and nom.split(':')[0] not in SEULS:
        return
    res = {}
    for qui in 'RC':
        d = f'{RACINE}/{qui}/{nom}'
        os.makedirs(d)
        if prep:
            prep(d)
        a = [x.replace('@D', d) for x in args]
        rc, out, err = lancer(qui, a, d, stdin, env, master)
        logs, out, err = journaux(out, err)
        if tete:
            err = err.split('\n')[0]
        res[qui] = (rc, masquer(out), masquer(err), [tuple(masquer(x) for x in l) for l in logs], arbre(d))
    if master and nom != 'version-master':
        res['R'] = nom_unique(res['R'])
    if SANS_ANCIEN and not JUGE.actif and nom in ('version', 'version-court'):
        res['R'] = version_sans_ancien(nom, res['R'], res['C'])
    if nom == 'assistant-adresse':
        JUGE.ecart('accueil sans assistant', lambda r, c, cmp: adresse_refusee(r, c, cmp),
                   f'{nom} [erreurs]', res['R'][2], res['C'][2], comparer)
    if not AJOUT_ASSISTANT and nom in ('ajout-illisible', 'ajout-invalide'):
        for i, point in enumerate(('code', 'sortie', 'erreurs', 'journal', 'fichiers')):
            if i in (0, 2):
                attendu = 2 if not i else 'Ajoutez le récepteur dans Réglages › Station\n'
                JUGE.ecart('ajout dans Réglages', lambda r, c, cmp, v=attendu: (v, c),
                           f'{nom} [{point}]', res['R'][i], res['C'][i], comparer)
            else:
                comparer(f'{nom} [{point}]', res['R'][i], res['C'][i])
        return
    cmp_n = comparer if nom == 'assistant-adresse' else servi(nom, res)
    for i, what in enumerate(('code', 'sortie', 'erreurs', 'journal', 'fichiers')):
        if what == 'erreurs' and nom in ('usage', 'usage-master', 'usage-apres'):
            JUGE.ecart('ajout dans Réglages', aide_ajout, f'{nom} [{what}]', res['R'][i], res['C'][i], comparer)
            continue
        if nom == 'assistant-adresse' and what == 'erreurs':
            continue
        cmp_n(f'{nom} [{what}]', res['R'][i], res['C'][i])


# ---- Fichiers d'essai ---------------------------------------------------------------------------
CONFIG = '''[station]
name = "Essai"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:5015"
[pipeline.station]
station_id = 12
llh = [45.1, 5.7, 312.4]
[[pipeline.output]]
kind = "ntrip"
host = "caster.example"
mountpoint = "MP1"
password_file = "secrets/caster"
'''

RTKBASE = '''# settings for run_cast.sh
[general]
version=2.7.0
[main]
position='47.0983869 -1.2655108 36.40'
com_port='ttyUSB0'
com_port_settings='115200:8:n:1'
receiver='Unicore_UM980'
receiver_format='rtcm3'
antenna_info='ADVNULLANTENNA'
tcp_port='5015'
[ntrip_A]
svr_addr_a='caster.centipede.fr'
svr_port_a='2101'
svr_pwd_a='mot-de-passe-a'
mnt_name_a='MABASE'
[ntrip_B]
svr_addr_b='192.0.2.8'
svr_port_b='2101'
svr_pwd_b='mot-de-passe-b'
mnt_name_b='MABASE'
[rtcm_svr]
rtcm_svr_port='5016'
'''


def ecrire(rel, texte, mode=0o644):
    def f(d):
        p = os.path.join(d, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, 'wb') as h:
            h.write(texte.encode() if isinstance(texte, str) else texte)
        os.chmod(p, mode)
    return f


def plusieurs(*fs):
    def f(d):
        for x in fs:
            x(d)
    return f


def commandes():
    s = scenario
    s('version', ['--version'])
    s('version-court', ['-V', '--bogus'])
    s('version-master', ['--version'], master=True)
    s('usage', ['--bogus'])
    s('usage-master', ['-x'], master=True)
    s('usage-apres', ['--check', '--nope', '--version'])
    for i, a in enumerate(['--config', '-c', '--enroll-attempts', '--enroll-invitation', '--print-profile', '--port',
                           '--apply-profile', '--diff-profile', '--restore-profile', '--simulate-ublox', '--baud',
                           '--import-rtkbase', '--upgrade-firmware', '--tcp', '--expect-version', '--device',
                           '--rtcm-ready', '--enabled', '--septentrio-login', '--backup-keygen', '--list-backup',
                           '--restore-backup', '--identity', '--to']):
        s(f'manque-{i}', [a])
    for i, v in enumerate(['0', '7', '255', '256', '', '+', '-1', '+3', 'abc', '3 ', '00006', '99999999999999999999']):
        s(f'tentatives-{i}', ['--enroll-attempts', v, '--enroll-invitation', 'x.json', '-c', '@D/s.toml'])
    s('tentatives-seules', ['--enroll-attempts', '2'])
    s('appairage-combine', ['--enroll-invitation', 'x.json', '--check'])
    s('appairage-combine2', ['--check', '--enroll-invitation', 'x.json'])
    s('appairage-combine3', ['--enroll-invitation', 'x.json', '-c', 'a', '--yes'])
    s('baud-faux', ['--baud', '12x', '--check'])
    s('baud-vide', ['--baud', '', '--check'])
    s('simulate-court', ['--simulate-unicore', 'a'])
    # --check
    s('check-absent', ['--check', '-c', '@D/absent.toml'])
    s('check-dossier', ['--check', '-c', '@D'])
    s('check-ok', ['--check', '-c', '@D/s.toml'], ecrire('s.toml', CONFIG))
    s('check-ok-master', ['--check', '-c', '@D/s.toml'], ecrire('s.toml', CONFIG), master=True)
    s('check-env', ['--check'], ecrire('s.toml', CONFIG), env={'STATION_CONFIG': 's.toml'})
    s('check-relatif', ['--check', '-c', 's.toml'], ecrire('s.toml', CONFIG))
    s('check-utf8', ['--check', '-c', '@D/s.toml'], ecrire('s.toml', b'[station]\nname = "\xff"\n'))
    s('check-vide', ['--check', '-c', '@D/s.toml'], ecrire('s.toml', '[station]\nname = "x"\n'))
    s('check-hub-url', ['--check', '-c', '@D/s.toml'],
      ecrire('s.toml', CONFIG + '[[hub]]\nurl = "pas une url"\ntoken_file = "t"\n'))
    s('check-hub-espace', ['--check', '-c', '@D/s.toml'],
      ecrire('s.toml', CONFIG + '[[hub]]\nurl = "https://a b"\ntoken_file = "t"\n'))
    s('check-snmp', ['--check', '-c', '@D/s.toml'],
      ecrire('s.toml', CONFIG + '[snmp]\ncommunity_env = "X"\nroot_oid = "1.3.x"\n'))
    s('check-snmp-listen', ['--check', '-c', '@D/s.toml'],
      ecrire('s.toml', CONFIG + '[snmp]\nlisten = "nulle part"\ncommunity_env = "X"\n'))
    s('check-push', ['--check', '-c', '@D/s.toml'],
      ecrire('s.toml', CONFIG + '[[pipeline.output]]\nkind = "rinex"\ndir = "r"\npush = "sans-deux-points"\n'))
    s('check-version', ['--check', '-c', '@D/s.toml'], ecrire('s.toml', 'version = 2\n' + CONFIG))
    s('check-master-seul', ['--check', '-c', '@D/s.toml'],
      ecrire('s.toml', CONFIG + CONFIG.split('[station]\nname = "Essai"\n')[1].replace('"base"', '"b2"')))
    # --septentrio-login
    s('login-fichier', ['--septentrio-login', '@D/l.txt', '-c', '@D/etc/s.toml'], ecrire('l.txt', 'admin\nsecret\n'))
    s('login-stdin', ['--septentrio-login', '-', '-c', '@D/s.toml'], stdin=b'user\npass\n')
    s('login-rtkbase', ['--septentrio-login', '@D/l.cfg'], ecrire('l.cfg', 'login, admin, s3cret\n'),
      env={'STATION_CONFIG': 'conf/s.toml'})
    s('login-invalide', ['--septentrio-login', '@D/l.txt'], ecrire('l.txt', 'seul\n'))
    s('login-vide-stdin', ['--septentrio-login', '-'], stdin=b'')
    s('login-utf8', ['--septentrio-login', '-'], stdin=b'\xff\nx\n')
    s('login-absent', ['--septentrio-login', '@D/absent'])
    s('login-sans-dossier', ['--septentrio-login', '-', '-c', 'station.toml'], stdin=b'a\nb\n')
    # sauvegardes
    s('keygen', ['--backup-keygen', '@D/cle.txt'])
    s('keygen-existe', ['--backup-keygen', '@D/cle.txt'], ecrire('cle.txt', 'x'))
    s('keygen-dossier-absent', ['--backup-keygen', '@D/non/cle.txt'])
    s('list-sans-identite', ['--list-backup', '@D/a.age'])
    s('list-absente', ['--list-backup', '@D/a.age', '--identity', '@D/cle.txt'])
    s('restore-absente', ['--restore-backup', '@D/a.age', '--identity', '@D/cle.txt', '--to', '@D/r'])
    s('now-sans-section', ['--backup-now', '-c', '@D/s.toml'], ecrire('s.toml', CONFIG))
    s('now-absente', ['--backup-now', '-c', '@D/s.toml'])
    # --print-profile
    for m in ['ublox_x20p', 'ublox_brut', 'um980', 'mosaic', 'f9p', 'x20p_brut']:
        s(f'profil-{m}', ['--print-profile', m])
        s(f'profil-{m}-cfg', ['--print-profile', m, '-c', '@D/s.toml', '--persist'], ecrire('s.toml', CONFIG))
    for p in ['uart1', 'COM2', ' usb ', 'usb2', 'x']:
        s(f'profil-port-{p.strip()}', ['--print-profile', 'mosaic', '--port', p])
    s('profil-cfg-faux', ['--print-profile', 'um980', '-c', '@D/s.toml'], ecrire('s.toml', 'x = = 1'), tete=True)
    # --import-rtkbase
    s('rtk-ok', ['--import-rtkbase', '@D/settings.conf', '-c', '@D/etc/s.toml', '--enabled', 'ntrip_a,ntrip_b',
                 '--device', '/dev/serial/by-id/usb-FTDI_X-if00-port0'],
      plusieurs(ecrire('settings.conf', RTKBASE), ecrire('etc/.garde', '')))
    s('rtk-bloquant', ['--import-rtkbase', '@D/settings.conf', '-c', '@D/s.toml'],
      ecrire('settings.conf', RTKBASE.replace("'rtcm3'", "'ubx'")))
    s('rtk-force', ['--import-rtkbase', '@D/settings.conf', '-c', '@D/s.toml', '--force'],
      ecrire('settings.conf', RTKBASE.replace("'rtcm3'", "'ubx'")))
    s('rtk-existe', ['--import-rtkbase', '@D/settings.conf', '-c', '@D/s.toml'],
      plusieurs(ecrire('settings.conf', RTKBASE), ecrire('s.toml', CONFIG)))
    s('rtk-remplace', ['--import-rtkbase', '@D/settings.conf', '-c', '@D/s.toml', '--replace', '--enabled', 'ntrip_a'],
      plusieurs(ecrire('settings.conf', RTKBASE), ecrire('s.toml', CONFIG, 0o640)))
    s('rtk-device-double', ['--import-rtkbase', '@D/settings.conf', '--device', '/dev/a', '--device', 'main=/dev/b'],
      ecrire('settings.conf', RTKBASE))
    s('rtk-enabled-faux', ['--import-rtkbase', '@D/settings.conf', '--enabled', 'ntrip_z'], ecrire('settings.conf', RTKBASE))
    s('rtk-absent', ['--import-rtkbase', '@D/absent.conf'])
    s('rtk-pret', ['--import-rtkbase', '@D/settings.conf', '-c', '@D/s.toml', '--rtcm-ready', ' main , ,x'],
      ecrire('settings.conf', RTKBASE.replace("'rtcm3'", "'ubx'")))
    s('rtk-septentrio', ['--import-rtkbase', '@D/rtk/settings.conf', '-c', '@D/s.toml'],
      plusieurs(ecrire('rtk/settings.conf', RTKBASE.replace('Unicore_UM980', 'Septentrio_Mosaic-X5')),
                ecrire('rtk/receiver_cfg/Septentrio_Mosaic-X5_4.15.cfg', 'login, admin, pw\nsetDataInOut\n'),
                ecrire('rtk/receiver_cfg/Septentrio_Mosaic-X5.cfg', 'setDataInOut\n')))
    s('rtk-master', ['--import-rtkbase', '@D/settings.conf', '-c', '@D/s.toml', '--enabled', 'ntrip_a,ntrip_b'],
      ecrire('settings.conf', RTKBASE), master=True)


# ---- Assistant de mise en route ---------------------------------------------------------------------
class Caster:
    """Faux caster NTRIP : réponse fixe à une demande de source ; requêtes reçues."""

    def __init__(self, rep):
        self.rep, self.recu = rep, []
        self.l = socket.socket()
        self.l.bind(('127.0.0.1', 0))
        self.l.listen(8)
        self.port = self.l.getsockname()[1]
        threading.Thread(target=self.boucle, daemon=True).start()

    def boucle(self):
        while True:
            try:
                c, _ = self.l.accept()
            except OSError:
                return
            c.settimeout(5)
            d = b''
            try:
                while b'\r\n\r\n' not in d and b'\n\n' not in d:
                    x = c.recv(4096)
                    if not x:
                        break
                    d += x
                self.recu.append(re.sub(rb':\d+\r\n', b':<port>\r\n', d))
                if self.rep is not None:
                    c.sendall(self.rep)
                    time.sleep(0.2)
            except OSError:
                pass
            c.close()

    def fin(self):
        self.l.close()


def requete(port, methode, chemin, corps=None, entetes=None, *, brut=False):
    h = dict(entetes or {})
    c = http.client.HTTPConnection('127.0.0.1', port, timeout=30)
    if isinstance(corps, (dict, list)):
        corps = json.dumps(corps).encode()
        h.setdefault('Content-Type', 'application/json')
    c.request(methode, chemin, body=corps, headers=h)
    r = c.getresponse()
    b = r.read()
    garde = {k: v for k, v in r.getheaders() if k.lower() in ('content-type', 'allow', 'cache-control', 'x-content-type-options', 'location')}
    c.close()
    texte = b.decode(errors='replace')
    return r.status, sorted(garde.items()), texte if brut else masquer(texte)


# Racine de l'assistant (décision du 17/12/2026) : le programme unique C ne sert plus l'ancienne page
# de l'assistant (setup.html, propre au Rust) ; « / » mène à l'assistant Vigie, comme « /vigie ».
VIGIE_ASSISTANT = (302, [('cache-control', 'no-store'), ('location', '/vigie/mise-en-route.html')], '')


def page_assistant(nom, actions, rr, rc, cmp=None):
    """Pour chaque GET ou HEAD de « / » : vérifie que le Rust sert sa page (200, HTML) et que le C
    répond exactement VIGIE_ASSISTANT, puis rend les réponses du C avec celle du Rust à cette place ;
    toutes les autres réponses sont comparées telles quelles."""
    cmp = cmp or comparer
    rc = list(rc)
    for k, a in enumerate(actions):
        if racine_assistant(a) and k < len(rr) and k < len(rc):
            rc[k] = page_assistant_un(nom, k, rr[k], rc[k], cmp)
    return rc


def racine_assistant(action):
    return action['p'] == '/' and action.get('m', 'GET') in ('GET', 'HEAD')


def page_assistant_un(nom, k, r, c, cmp):
    """La réponse k (GET ou HEAD de « / ») : vérifiée, puis celle du Rust à la place de celle du C."""
    cmp(f'{nom} [réponse {k} : « / » mène à l\'assistant Vigie (Rust : ancienne page)]',
        (200, 'text/html; charset=utf-8', VIGIE_ASSISTANT), (r[0], dict(r[1]).get('content-type'), c))
    return r if c == VIGIE_ASSISTANT else c


def essai_page_assistant():
    """L'outil de l'écart : vrai couple ramené à l'égalité ; contre-épreuves en écart (C qui sert encore
    l'ancienne page, C qui mène ailleurs, C sans cache-control)."""
    page = (200, [('cache-control', 'no-store'), ('content-type', 'text/html; charset=utf-8')], '<!doctype html>')
    autre = (200, [], '{"ok":true}')
    actions = [{'p': '/'}, {'m': 'HEAD', 'p': '/'}, {'p': '/health'}]
    rr = [page, (200, page[1], ''), autre]

    def essai(rc):
        vus = []
        x = page_assistant('essai', actions, rr, rc, lambda _n, a, b: vus.append(a != b))
        return any(vus) or x != rr
    with JUGE.auto_essai('page_assistant'):
        comparer('essai page_assistant : vrai couple ; ancienne page, ailleurs, sans cache-control', (False, True, True, True),
                 (essai([VIGIE_ASSISTANT, VIGIE_ASSISTANT, autre]), essai(rr),
                  essai([(302, [('cache-control', 'no-store'), ('location', '/vigie/accueil.html')], ''), VIGIE_ASSISTANT, autre]),
                  essai([(302, [('location', '/vigie/mise-en-route.html')], ''), VIGIE_ASSISTANT, autre])))


# ---- Accès à l'assistant (écart voulu) : le Rust tire un code, l'écrit dans le journal et le demande dans
# X-Setup-Code ; le C a la même connexion qu'une Station en service. Les outils acces_* vérifient la forme
# du Rust, puis en font exactement ce que le C doit répondre ; tout le reste est comparé tel quel.
RESERVE = re.compile(r'/api/setup/|/api/position/parse$')
SANS_SESSION = (401, [('content-type', 'application/json')])
CODE_ERREURS, CODE_JOURNAL = ' et saisissez le code <code>', ' — code <code>'
SESSION_OUVERTE = 'connexion : session ouverte pour 127.0.0.1 (appareil <id>)\n'
MDP_CREE = 'connexion : mot de passe de la station créé\n'
MDP_BANC = 'motdepasse-du-banc'


def ouvrir_page(port, choisir):
    """En-tête Cookie d'une session du C : « admin » (Station neuve), ou premier mot de passe choisi."""
    c = http.client.HTTPConnection('127.0.0.1', port, timeout=60)
    c.request('POST', '/api/login/setup' if choisir else '/api/login',
              body=json.dumps({'password': MDP_BANC if choisir else 'admin'}).encode(), headers={'Content-Type': 'application/json'})
    x = c.getresponse()
    x.read()
    c.close()
    return {'Cookie': (x.getheader('set-cookie') or '').split(';')[0]} if x.status == 200 else {}


def acces_du_journal(p, port, choisir):
    """Lit la sortie d'erreur jusqu'à l'annonce de l'assistant : (lignes, en-têtes d'accès) ; le code
    pour le Rust, la session pour le C (reconnu à son annonce sans code)."""
    lignes = []
    while True:
        l = p.stderr.readline().decode(errors='replace')
        lignes.append(l)
        if not l:
            return lignes, {}
        m = re.search(r'saisissez le code ([A-Z2-9]{5}-[A-Z2-9]{5})', l)
        if m:
            return lignes, {'X-Setup-Code': m.group(1)}
        if 'Assistant de mise en route' in l:
            return lignes, ouvrir_page(port, choisir)


def acces_action(entrees, code):
    """En-têtes d'une action : « bon », « minuscules » (code du Rust tapé autrement), un faux code, rien."""
    if code == 'minuscules' and 'X-Setup-Code' in entrees:
        return {**entrees, 'X-Setup-Code': entrees['X-Setup-Code'].lower().replace('-', ' ')}
    if code in ('bon', 'minuscules'):
        return entrees
    # Faux code : la session reste présentée, c'est le code seul qui est refusé (le Rust ignore ce cookie).
    session = {k: v for k, v in entrees.items() if k == 'Cookie'}
    return {'X-Setup-Code': code, **session} if code else {}


def acces_change(a):
    """Ce que le C répond autrement que le Rust à cette action : « 401 » (route réservée sans session),
    « 404 » (route du code, session ouverte), sinon None."""
    if not RESERVE.match(a['p']):
        return None
    if a.get('code') not in ('bon', 'minuscules'):
        return 401
    return 404 if a['p'] == '/api/setup/login' else None


def acces_reponse(nom, a, r, c, cmp):
    """Ce que le C doit répondre à une action que acces_change désigne : 401 login_required avant tout le
    reste, ou 404 sans corps. Le Rust, lui, répondait à la route du code."""
    if acces_change(a) == 404:
        cmp(f'{nom} [la route du code existe dans le Rust, pas dans le C]', (200, 404), (r[0], c[0]))
        return (404, [], ''), c
    try:
        j = json.loads(c[2])
    except ValueError:
        j = {}
    cmp(f'{nom} [sans session : login_required]', 'login_required', j.get('code') if isinstance(j, dict) else None)
    return SANS_SESSION + (c[2],), c


def acces_reponses(nom, actions, rr, rc):
    """Rust contre C : les réponses du Rust, celles que acces_change désigne ramenées à ce que le C doit dire."""
    return [acces_reponse(nom, a, r, c, comparer)[0] if acces_change(a) else r
            for a, r, c in itertools.zip_longest(actions[:len(rr)], rr, rc[:len(rr)], fillvalue=(0, [], ''))]


def acces_erreurs(nom, propre, r, c, cmp):
    """Sortie d'erreur : la phrase du code en moins ; en plus, la ligne propre au C de l'accès pris par le
    banc (session ouverte avec « admin », ou premier mot de passe choisi)."""
    cmp(f'{nom} [code annoncé par le Rust, jamais par le C ; accès noté une fois]', (1, 0, 0, 1),
        (r.count(CODE_ERREURS), c.count('code'), c.count('saisissez'), c.count(propre)))
    return r.replace(CODE_ERREURS, ''), c.replace(propre, '')


def acces_journal(nom, r, c, cmp):
    """Journal : la phrase du code en moins, à la fin de la ligne qui annonce l'assistant."""
    cmp(f'{nom} [code dans le journal du Rust, jamais dans celui du C]', (1, 0),
        (sum(l[2].endswith(CODE_JOURNAL) for l in r), sum('code' in l[2] for l in c)))
    return [(*l[:2], l[2].removesuffix(CODE_JOURNAL)) for l in r], c


def acces_fichiers(nom, r, c, cmp):
    """Fichiers : ui-password et sessions.json du C, en 0600 dans un dossier en 0700, en plus de ceux du Rust."""
    propres = {'etc/secrets/ui-password': '<empreinte>\n', 'etc/secrets/sessions.json': None}
    vus = {x[0]: x for x in c if x[0] in propres}
    cmp(f'{nom} [ui-password et sessions.json : fichiers en 0600]', {k: ('f', '0o600') for k in propres}, {k: v[1:3] for k, v in vus.items()})
    cmp(f'{nom} [ui-password : une empreinte seulement]', propres['etc/secrets/ui-password'], vus.get('etc/secrets/ui-password', (0,) * 4)[3])
    cmp(f'{nom} [dossier secrets en 0700]', [('etc/secrets', 'd', '0o700')], [x for x in c if x[0] == 'etc/secrets'])
    noms = {x[0] for x in r}
    return r, [x for x in c if x[0] not in vus and not (x[0] in ('etc', 'etc/secrets') and x[0] not in noms)]


def essai_acces():
    """Les outils acces_* : vrais couples ramenés à l'égalité ; contre-épreuves en écart."""
    def ecart(f, *args):
        vus = []
        r, c = f('essai', *args, lambda _n, a, b: vus.append(a != b))
        return any(vus) or r != c
    refus = SANS_SESSION + ('{"code":"login_required"}',)
    sauve = {'p': '/api/setup/save'}
    rust = (401, [], '{"error":"code"}')
    err = f'  Assistant : ouvrez http://x:<port>{CODE_ERREURS}\n'
    ligne = ('INFO', 's', 'assistant sur http://x:<port>')
    neuf = '  Assistant : ouvrez http://x:<port>\n' + SESSION_OUVERTE
    toml = ('etc/station.toml', 'f', '0o640', 'x')
    plus = [('etc/secrets', 'd', '0o700'), ('etc/secrets/sessions.json', 'f', '0o600', '{}'),
            ('etc/secrets/ui-password', 'f', '0o600', '<empreinte>\n')]
    with JUGE.auto_essai('acces'):
        code = {'p': '/api/setup/login', 'code': 'bon'}
        comparer('essai acces_reponse : vrais couples ; C qui répond comme le Rust, C avec un en-tête de plus, route du code gardée',
                 (False, False, False, True, True, True),
                 (ecart(acces_reponse, sauve, rust, refus), ecart(acces_reponse, {'p': '/api/setup/login'}, rust, refus),
                  ecart(acces_reponse, code, (200, [], '{}'), (404, [], '')), ecart(acces_reponse, sauve, rust, rust),
                  ecart(acces_reponse, sauve, rust, (401, [*refus[1], ('x', 'y')], refus[2])),
                  ecart(acces_reponse, code, (200, [], '{}'), (200, [], '{}'))))
        comparer('essai acces_journal : vrai couple ; code encore dans le journal du C, ligne de moins', (False, True, True),
                 (ecart(acces_journal, [(*ligne[:2], ligne[2] + CODE_JOURNAL)], [ligne]),
                  ecart(acces_journal, [(*ligne[:2], ligne[2] + CODE_JOURNAL)], [(*ligne[:2], ligne[2] + CODE_JOURNAL)]),
                  ecart(acces_journal, [(*ligne[:2], ligne[2] + CODE_JOURNAL)], [])))
        comparer('essai acces_erreurs : vrai couple ; code encore écrit par le C, session de trop, autre texte',
                 (False, True, True, True),
                 (ecart(acces_erreurs, SESSION_OUVERTE, err, neuf), ecart(acces_erreurs, SESSION_OUVERTE, err, err + SESSION_OUVERTE),
                  ecart(acces_erreurs, SESSION_OUVERTE, err, neuf + SESSION_OUVERTE), ecart(acces_erreurs, SESSION_OUVERTE, err, neuf + 'x')))
        comparer('essai acces_fichiers : vrai couple ; lisible par tous, mot de passe en clair, fichier de trop',
                 (False, True, True, True),
                 (ecart(acces_fichiers, [toml], [toml] + plus),
                  ecart(acces_fichiers, [toml], [toml] + plus[:2] + [('etc/secrets/ui-password', 'f', '0o644', '<empreinte>\n')]),
                  ecart(acces_fichiers, [toml], [toml] + plus[:2] + [('etc/secrets/ui-password', 'f', '0o600', 'admin\n')]),
                  ecart(acces_fichiers, [toml], [toml] + plus + [('etc/x', 'f', '0o600', '')])))


def acces_juger(point, outil, a, b, nomme=True):
    """Un point de l'écart. nomme : le nom servi d'abord (Rust contre C : déjà ramené, voir servi)."""
    def f(r, c, cmp):
        return outil(nom_servi(point, r, c, cmp) if nomme and JUGE.actif else r, c, cmp)
    JUGE.ecart('accès à l\'assistant', f, point, a, b, comparer)


def ports_fictifs(e, d):
    """Emplacements propres au scénario, isolés des ports de la machine d'essai."""
    materiel = d + '.ports'
    os.makedirs(materiel + '/sys/class/tty', exist_ok=True)
    for nom in ('by-id', 'by-path'):
        os.makedirs(materiel + '/dev/serial/' + nom, exist_ok=True)
    e.update(STATION_DEV_DIR=materiel + '/dev', STATION_SYS_DIR=materiel + '/sys',
             STATION_SERIAL_BY_ID=materiel + '/dev/serial/by-id',
             STATION_SERIAL_BY_PATH=materiel + '/dev/serial/by-path')
    e['STATION_BASE_DIR'] = d + '.etat'
    # Les visiteurs du banc, sur 127.0.0.1, tiennent lieu d'appareils du réseau local.
    e['STATION_LOCAL_NETWORKS'] = '127.0.0.0/8'
    os.makedirs(e['STATION_BASE_DIR'], exist_ok=True)


def programme_c(qui):
    return (qui == 'C' and not JUGE.geler) or (qui == 'R' and not JUGE.rust_place_r)


def service_pret(p, port):
    fin = time.monotonic() + 60
    while time.monotonic() < fin and p.poll() is None:
        try:
            socket.create_connection(('127.0.0.1', port), 0.2).close()
            return
        except OSError:
            time.sleep(0.05)
    if p.poll() is None:
        p.terminate()
    sortie, journal = p.communicate(timeout=30)
    raise RuntimeError(f"Station indisponible sur {port} : {sortie[-400:]!r} {journal[-500:]!r}")


AJOUT_ASSISTANT = False  # seul le Rust de référence lance encore un assistant
ACCUEIL = (302, [('cache-control', 'no-store'), ('location', '/vigie/accueil.html')], '')
INCONNUE = {'error': 'route inconnue', 'code': 'not_found', 'retryable': False, 'retry_after_s': None, 'request_id': None}


def eprouver_ajout(nom, port, d, existante, master):
    """Les anciens cas de /api/setup/save passent maintenant par les réglages courants."""
    import tomllib
    chemin = '/api/vigie/settings/apply'
    fichier = f'{d}/etc/station.toml'
    with open(fichier, 'rb') as f:
        avant = f.read()
    ident = 'base2' if existante else 'base'
    entree = {'kind': 'tcp', 'address': '127.0.0.1:5016'} if master else {
        'kind': 'serial', 'device': d + '.ports/dev/ttyACM0', 'baud': 115200}
    ajout = dict(op='receiver_add', id=ident, input=entree, station_id=12, antenna='TRM57971.00     NONE')
    position = dict(op='position_set', pipeline=ident, lat=45.123456789123, lon=5.98765432155, h=312.45678,
                    frame='RGF93', origin='rapport IGN')
    sortie = dict(op='caster_set', pipeline=ident, host='127.0.0.1', port=2101, mountpoint='MP2',
                  password='secret-du-banc', user='u')
    for changements in ([], [dict(ajout, station_id=5000)], [dict(ajout, input={'kind': 'usb'})],
                        [ajout, dict(position, lat=91)], [ajout, dict(sortie, host=' ')],
                        [{'op': 'update_signing_key', 'key': 'ed25519:abc'}]):
        st, _, t = requete(port, 'POST', chemin, {'changes': changements})
        # Clé des mises à jour : geste protégé, une session est demandée avant tout examen.
        cle = any(c.get('op') == 'update_signing_key' for c in changements)
        comparer(f'{nom} [refus du changement]', (401, 'session_required') if cle else (422, 'settings_refused'),
                 (st, json.loads(t).get('code')))
    for malforme in (b'{', b'[1]', b'{}'):
        st, _, t = requete(port, 'POST', chemin, malforme, {'Content-Type': 'application/json'})
        comparer(f'{nom} [corps refusé {malforme}]', (422, 'settings_refused'), (st, json.loads(t).get('code')))
    st, _, t = requete(port, 'POST', chemin, {'changes': [ajout]}, {'Forwarded': 'for=127.0.0.1'})
    comparer(f'{nom} [ajout relayé sans session]', 401, st)
    with open(fichier, 'rb') as f:
        comparer(f'{nom} [aucun changement après les refus]', avant, f.read())
    changements = [ajout, sortie] if master else [ajout, position, sortie]
    # La date fait partie du nom de la copie à contrôler sur le disque.
    st, _, t = requete(port, 'POST', chemin, {'changes': changements}, brut=True)
    bilan = json.loads(t)
    comparer(f'{nom} [enregistrement depuis les réglages]', (202, True, 2), (st, bilan.get('applied'), bilan.get('restart_in_s')))
    if st != 202:
        return
    with open(fichier, 'rb') as f:
        contenu = f.read()
    cfg = tomllib.loads(contenu.decode())
    pipes = cfg['pipeline']
    chaine = pipes[-1]
    comparer(f'{nom} [récepteur enregistré]', (1 + int(existante), ident, 12, entree),
             (len(pipes), chaine['id'], chaine['station']['station_id'], chaine['input'][0]))
    comparer(f'{nom} [position explicite]', not master, 'llh' in chaine['station'])
    caster = chaine['output'][-1]
    comparer(f'{nom} [caster déclaré]', ('127.0.0.1', 'MP2', 'u'), (caster['host'], caster['mountpoint'], caster['user']))
    with open(os.path.join(d, 'etc', caster['password_file']), 'rb') as f:
        comparer(f'{nom} [secret privé séparé]', (0o600, True, False),
                 (os.fstat(f.fileno()).st_mode & 0o777, f.read().strip() == b'secret-du-banc', b'secret-du-banc' in contenu))
    if not re.fullmatch(r'station\.toml\.avant-reglage-\d{8}T\d{6}Z-[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}', bilan['backup']):
        raise AssertionError(f"{nom} : nom de copie inattendu {bilan['backup']!r}")
    with open(os.path.join(d, 'etc', bilan['backup']), 'rb') as f:
        comparer(f'{nom} [copie exacte]', avant, f.read())


def accueil(nom, qui, master, add, d, e, port, actions):
    """L'Accueil de la Station C. Toutes les actions de l'ancien banc sont rejouées,
    puis on essaie les nouvelles routes sur les mêmes données."""
    fichier = e['STATION_CONFIG']
    caster = nom.startswith('caster-') and AJOUT_ASSISTANT
    if caster or add:
        # Chaîne suspendue, aucun flux. Avant le retrait du serveur d'ajout, on l'utilise
        # pour les seuls essais de connexion au faux caster.
        initiale = CONFIG.replace('[[pipeline]]', '[[pipeline]]\nenabled = false').replace('caster.example', '127.0.0.1')
        initiale += f'\n[api]\nlisten = "127.0.0.1:{port}"\n'
        os.makedirs(os.path.dirname(fichier), exist_ok=True)
        with open(fichier, 'w') as f:
            f.write(initiale)
    else:
        initiale = f'version = 1\n[station]\nauto_receivers = true\n[api]\nlisten = "127.0.0.1:{port}"\n'
    p = subprocess.Popen(binaire(qui, master) + (['--add-receiver'] if caster else []), cwd=d, env=e,
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    sorties = []
    try:
        service_pret(p, port)
        with JUGE.controles('accueil sans assistant'):
            with open(fichier) as f:
                comparer(f'{nom} [configuration de départ]', initiale, f.read())
                if not add and not caster:
                    comparer(f'{nom} [configuration privée]', 0o600, os.fstat(f.fileno()).st_mode & 0o777)
            if not add and not caster:
                with open(f'{d}/etc/demarrage.json') as f:
                    comparer(f'{nom} [liste initiale]', (0o600, {'masque': False}),
                             (os.fstat(f.fileno()).st_mode & 0o777, json.load(f)))
            comparer(f'{nom} [aucun mot de passe créé]', False, os.path.lexists(f'{d}/etc/secrets/ui-password'))
            fichiers = [x[0] for x in arbre(d) if x[1] != 'd']
            listes = ['etc/station.toml'] if caster or add else ['etc/demarrage.json', 'etc/station.toml']
            comparer(f'{nom} [fichiers du premier démarrage]', listes, fichiers)
            for a in actions:
                h = dict(a.get('h', {}))
                if a.get('code'):
                    h.update(acces_action({}, a['code']))
                corps = a.get('corps')
                reponse = requete(port, a.get('m', 'GET'), a['p'], corps(d) if callable(corps) else corps, h)
                if a['p'] == '/api/status':
                    # Le service ajoute notamment les horloges et les mesures de la machine.
                    # L'intégralité de cet état est comparée par station-reseau/banc/api.py.
                    st, hs, brut = reponse
                    etat = json.loads(brut)
                    comparer(f'{nom} [état sans accès ni session distante]', (200, 'application/json', False),
                             (st, dict(hs).get('content-type'), etat['login_configured']))
                    reponse = (st, hs, json.dumps({k: etat[k] for k in ('pipelines', 'logged_in', 'local_access', 'has_session')}))
                sorties.append(reponse)
            if not caster:
                st, _, t = requete(port, 'GET', '/api/settings')
                reg = json.loads(t)
                comparer(f'{nom} [état sans accès implicite au matériel]', (200, [], int(add)),
                         (st, reg['ports'], len(reg['pipelines'])))
            with open(fichier) as f:
                comparer(f'{nom} [les anciennes routes ne modifient rien]', initiale, f.read())
            if nom in ('aucune-config', 'aucune-config-master', 'ajout', 'ajout-ok'):
                eprouver_ajout(nom, port, d, add, master)
    finally:
        if p.poll() is None:
            p.terminate()
        try:
            out, err = p.communicate(timeout=30)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()
            raise
    logs, out, err = journaux(out.decode(errors='replace'), err.decode(errors='replace'))
    erreurs = re.findall(r'saisissez le code|Error:|secret-du-banc|AddressSanitizer|runtime error:', err)
    journal = [(niveau, cible) for niveau, cible, message in logs
               if niveau == 'ERROR' or 'interface sur http://' in message or 'assistant sur http' in message]
    return (masquer(out), erreurs, journal, sorties, p.returncode, fichiers)


def comparer_accueil(nom, actions, res):
    """Les réponses encore communes restent comparées intégralement, notamment celles du faux caster.
    Les anciennes routes doivent avoir disparu, leur remplacement est éprouvé dans accueil()."""
    def verifier(quoi, a, r, c, cmp):
        if quoi == 'sortie':
            return r, c
        if quoi == 'réponse':
            chemin = a['p']
            if chemin == '/':
                cmp(f'{nom} [ancienne page HTML]', (200, 'text/html; charset=utf-8'), (r[0], dict(r[1]).get('content-type')))
                return ACCUEIL, c
            if chemin in ('/api/setup/save', '/api/setup/ports', '/api/setup/login', '/nulle/part') or (
                    chemin == '/api/setup/test-caster' and AJOUT_ASSISTANT and not nom.startswith('caster-')):
                return (404, 'application/json', INCONNUE), (c[0], dict(c[1]).get('content-type'), json.loads(c[2]))
            if chemin == '/api/status':
                return (200, {'pipelines': [], 'logged_in': True, 'local_access': True, 'has_session': False}), (c[0], json.loads(c[2]))
            if chemin == '/health' and a.get('m', 'GET') == 'GET':
                attendu = {'ok': True, 'health': 'warn', 'reason': 'aucun récepteur : branchez-en un'}
                return (200, attendu), (c[0], json.loads(c[2]))
            return r, c
        caster = AJOUT_ASSISTANT and nom.startswith('caster-')
        if quoi == 'erreurs':
            cmp(f'{nom} [ancien code de mise en route]', 1, r.count(CODE_ERREURS))
            return [], c
        if quoi == 'journal':
            cmp(f'{nom} [journal du Rust]', 1, sum(l[2].endswith(CODE_JOURNAL) for l in r))
            attendu = [('INFO', 'station_core::setup')] if caster else [('INFO', 'station_core')]
            return attendu, c
        if quoi == 'code':
            return -15 if caster else 0, c
        if quoi == 'fichiers':
            ajoute = nom in ('ajout', 'ajout-ok')
            cmp(f'{nom} [configuration du Rust]', nom in ('aucune-config', 'aucune-config-master', 'ajout', 'ajout-ok'),
                any(x[0] == 'etc/station.toml' for x in r))
            return (['etc/station.toml'] if ajoute or caster else ['etc/demarrage.json', 'etc/station.toml']), c
        raise AssertionError(quoi)

    for idx, quoi in enumerate(('sortie', 'erreurs', 'journal', 'réponses', 'code', 'fichiers')):
        r, c = res['R'][idx], res['C'][idx]
        if quoi == 'réponses':
            if len(r) != len(actions) or len(c) != len(actions):
                raise AssertionError(f'{nom} : réponse manquante')
            for k, action in enumerate(actions):
                JUGE.ecart('accueil sans assistant', lambda x, y, cmp, a=action: verifier('réponse', a, x, y, cmp),
                           f'{nom} [réponse {k}]', r[k], c[k], comparer)
        else:
            JUGE.ecart('accueil sans assistant', lambda x, y, cmp, q=quoi: verifier(q, None, x, y, cmp),
                       f'{nom} [{quoi}]', r, c, comparer)


def assistant(nom, prep, add, actions, master=False):
    if SEULS and nom not in SEULS:
        return
    res = {}
    ancien_ajout = add and AJOUT_ASSISTANT
    for qui in 'RC':
        d = f'{RACINE}/{qui}/{nom}'
        os.makedirs(d)
        if prep:
            prep(d)
        s = socket.socket()
        s.bind(('127.0.0.1', 0))
        port = s.getsockname()[1]
        s.close()
        e = {k: v for k, v in os.environ.items() if not k.startswith(('RUST_', 'STATION_'))}
        ports_fictifs(e, d)
        e.update({'STATION_LISTEN': f'127.0.0.1:{port}', 'STATION_CONFIG': f'{d}/etc/station.toml', 'HOME': d})
        moderne = programme_c(qui)
        if moderne and not ancien_ajout:
            res[qui] = accueil(nom, qui, master, add, d, e, port, actions)
            continue
        args = ['--add-receiver'] if add else []
        p = subprocess.Popen(binaire(qui, master) + args, cwd=d, env=e, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        err_lines, entrees = acces_du_journal(p, port, add)
        sorties = []
        for a in actions:
            a = dict(a)
            h = {**a.get('h', {}), **acces_action(entrees, a.get('code'))}
            corps = a.get('corps')
            if callable(corps):
                corps = corps(d)
            sorties.append(requete(port, a.get('m', 'GET'), a['p'], corps, h))
        try:
            rc = p.wait(timeout=10)
        except subprocess.TimeoutExpired:
            p.terminate()
            p.wait()
            rc = 'arrêté'
        out = p.stdout.read().decode(errors='replace')
        err = ''.join(err_lines) + p.stderr.read().decode(errors='replace')
        logs, out, err = journaux(out, err)
        res[qui] = (masquer(out), masquer(err), [tuple(masquer(x) for x in l) for l in logs], sorties, rc, arbre(d))
    if master:
        res['R'] = nom_unique(res['R'])
    if not ancien_ajout:
        comparer_accueil(nom, actions, res)
        return
    if not JUGE.actif:
        res['R'] = res['R'][:3] + (acces_reponses(nom, actions, res['R'][3], res['C'][3]),) + res['R'][4:]
        res['C'] = res['C'][:3] + (page_assistant(nom, actions, res['R'][3], res['C'][3]),) + res['C'][4:]
    cmp_n = servi(nom, res)
    for i, what in enumerate(('sortie', 'erreurs', 'journal', 'réponses', 'code', 'fichiers')):
        if what == 'réponses':
            for k, (a, b) in enumerate(zip(res['R'][i], res['C'][i])):
                if JUGE.actif and racine_assistant(actions[k]):
                    # banc figé : écart voulu de « / » jugé au rejeu contre le relevé du Rust de la référence
                    JUGE.ecart('page Vigie de l\'assistant', lambda r, c, cmp, k=k: (r, page_assistant_un(nom, k, r, c, cmp)),
                               f'{nom} [réponse {k}]', a, b, comparer)
                    continue
                if JUGE.actif and acces_change(actions[k]):
                    acces_juger(f'{nom} [réponse {k}]', lambda r, c, cmp, k=k: acces_reponse(nom, actions[k], r, c, cmp), a, b, False)
                    continue
                cmp_n(f'{nom} [réponse {k}]', a, b)
        elif what == 'erreurs':
            acces_juger(f'{nom} [{what}]', lambda r, c, cmp: acces_erreurs(nom, MDP_CREE + SESSION_OUVERTE if add else SESSION_OUVERTE, r, c, cmp), res['R'][i], res['C'][i])
        elif what == 'journal':
            acces_juger(f'{nom} [{what}]', lambda r, c, cmp: acces_journal(nom, r, c, cmp), res['R'][i], res['C'][i])
        elif what == 'fichiers':
            acces_juger(f'{nom} [{what}]', lambda r, c, cmp: acces_fichiers(nom, r, c, cmp), res['R'][i], res['C'][i])
        else:
            cmp_n(f'{nom} [{what}]', res['R'][i], res['C'][i])


def demande(caster_port=2101, **kw):
    r = {'name': ' Ma base ', 'input': {'kind': 'serial', 'device': '/dev/ttyACM0'},
         'position': {'lat': 45.123456789123, 'lon': 5.98765432155, 'h': 312.45678},
         'station_id': 12, 'antenna': 'TRM57971.00     NONE', 'frame': 'RGF93', 'origin': 'rapport IGN',
         'caster': {'host': 'caster.example', 'port': caster_port, 'mountpoint': 'MP1', 'password': 'secret'}}
    r.update(kw)
    return r


def assistants():
    bon = {'code': 'bon'}
    base = [
        {'p': '/'}, {'m': 'HEAD', 'p': '/'}, {'p': '/health'}, {'p': '/api/status'}, {'p': '/ui/common.js'},
        {'p': '/ui/inconnu.js'}, {'p': '/ui/%63harte.css'}, {'p': '/nulle/part'}, {'m': 'POST', 'p': '/health'},
        {'m': 'GET', 'p': '/api/setup/login'}, {'m': 'DELETE', 'p': '/api/setup/save'},
        {'m': 'POST', 'p': '/api/setup/login'}, {'m': 'POST', 'p': '/api/setup/login', 'code': 'faux'},
        {'m': 'POST', 'p': '/api/setup/login', 'code': 'minuscules'},
        {'p': '/api/setup/ports', 'code': 'bon'},
        {'m': 'POST', 'p': '/api/setup/save', 'corps': b'{}'},
        {'m': 'POST', 'p': '/api/setup/save', 'corps': b'{', 'h': {'Content-Type': 'application/json'}, **bon},
        {'m': 'POST', 'p': '/api/setup/save', 'corps': b'[1]', 'h': {'Content-Type': 'application/json'}, **bon},
        {'m': 'POST', 'p': '/api/setup/save', 'corps': {'input': {'kind': 'usb'}}, **bon},
        {'m': 'POST', 'p': '/api/setup/save', 'corps': demande(), 'code': 'faux'},
        {'m': 'POST', 'p': '/api/setup/save', 'corps': demande(caster={'host': ' ', 'mountpoint': 'M', 'password': 'p'}), **bon},
        {'m': 'POST', 'p': '/api/setup/save', 'corps': demande(position={'lat': 91, 'lon': 0, 'h': 0}), **bon},
        {'m': 'POST', 'p': '/api/setup/save', 'corps': demande(update_signing_key='ed25519:abc'), **bon},
        {'m': 'POST', 'p': '/api/setup/save', 'corps': demande(station_id=5000), **bon},
        {'m': 'POST', 'p': '/api/setup/test-caster', 'corps': b'x', **bon},
        {'m': 'POST', 'p': '/api/position/parse', 'corps': {'text': 'rien'}, **bon},
    ]
    assistant('aucune-config', None, False, base + [{'m': 'POST', 'p': '/api/setup/save', 'corps': demande(), **bon}])
    assistant('aucune-config-master', None, False,
              [{'m': 'POST', 'p': '/api/setup/login', **bon},
               {'m': 'POST', 'p': '/api/setup/save', 'corps': demande(input={'kind': 'tcp', 'address': '192.168.1.5:5015'},
                                                                      name='x' * 80, position=None, frame='f'), **bon}],
              master=True)
    verrou = [{'m': 'POST', 'p': '/api/setup/login', 'code': f'FAUX{i}'} for i in range(7)]
    assistant('verrou', None, False, verrou + [{'m': 'POST', 'p': '/api/setup/login', **bon},
                                               {'m': 'POST', 'p': '/api/setup/login', 'code': 'encore'}])
    # essais du caster : un faux caster par réponse
    for nom, rep in [('ok', b'ICY 200 OK\r\n\r\n'), ('auth', b'ERROR - Bad Password\r\n\r\n'),
                     ('http401', b'HTTP/1.1 401 Unauthorized\r\n\r\n'), ('absent', b'HTTP/1.1 404 Not Found\r\n\r\n'),
                     ('conflit', b'HTTP/1.1 409 Conflict\r\n\r\n'), ('ferme', b''), ('ok2', b'HTTP/1.1 200 OK\r\n\r\n')]:
        k = Caster(rep)
        for v in (1, 2):
            assistant(f'caster-{nom}-v{v}', None, False,
                      [{'m': 'POST', 'p': '/api/setup/test-caster',
                        'corps': {'host': '127.0.0.1', 'port': k.port, 'mountpoint': ' MP1 ', 'password': 'pw',
                                  'version': v, 'user': ['', 'u'][v - 1]}, **bon}])
        k.fin()
    s = socket.socket()
    s.bind(('127.0.0.1', 0))
    ferme = s.getsockname()[1]
    s.close()
    assistant('caster-refus', None, False, [{'m': 'POST', 'p': '/api/setup/test-caster',
                                             'corps': {'host': '127.0.0.1', 'port': ferme, 'mountpoint': 'M',
                                                       'password': 'p'}, **bon}])
    # ajout d'un récepteur
    cfg = ecrire('etc/station.toml', CONFIG)
    assistant('ajout', cfg, True, [{'p': '/api/setup/ports', **bon}, {'m': 'POST', 'p': '/api/setup/login', **bon},
                                   {'m': 'POST', 'p': '/api/setup/save', 'corps': demande(), **bon}])
    assistant('ajout-ok', cfg, True, [{'m': 'POST', 'p': '/api/setup/save',
                                       'corps': demande(caster={'host': 'c2', 'mountpoint': 'MP2', 'password': 'x', 'user': 'u'}),
                                       **bon}])
    scenario('ajout-illisible', ['--add-receiver', '-c', '@D/absent.toml'])
    scenario('ajout-invalide', ['--add-receiver', '-c', '@D/s.toml'], ecrire('s.toml', '[station]\nname = "x"\n'))
    scenario('assistant-adresse', [], env={'STATION_LISTEN': 'nulle-part', 'STATION_CONFIG': 'etc/s.toml'})


# ---- Appairage initial -------------------------------------------------------------------------
PKI = {}


def pki():
    d = f'{RACINE}/pki'
    os.makedirs(d)
    run = lambda *a: subprocess.run(list(a), check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    run('openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', f'{d}/ac.key', '-out', f'{d}/ac.pem',
        '-days', '2', '-subj', '/CN=AC du banc')
    run('openssl', 'req', '-newkey', 'rsa:2048', '-nodes', '-keyout', f'{d}/hub.key', '-out', f'{d}/hub.csr', '-subj',
        '/CN=127.0.0.1')
    with open(f'{d}/ext.cnf', 'w') as f:
        f.write('subjectAltName=IP:127.0.0.1\nbasicConstraints=critical,CA:FALSE\n')
    run('openssl', 'x509', '-req', '-in', f'{d}/hub.csr', '-CA', f'{d}/ac.pem', '-CAkey', f'{d}/ac.key',
        '-CAcreateserial', '-out', f'{d}/hub.pem', '-days', '2', '-extfile', f'{d}/ext.cnf')
    with open(f'{d}/ac.pem') as f:
        PKI.update(ac=f.read(), cert=f'{d}/hub.pem', key=f'{d}/hub.key')
    # banc figé (tools/banc_gel.py) : l'AC et le certificat tirés ici sont propres au passage, et
    # l'empreinte de l'invitation (qui contient l'AC) aussi
    JUGE.noter_pem('PKI_AC', PKI['ac'])
    with open(PKI['cert']) as f:
        JUGE.noter_pem('PKI_CERT', f.read())
    JUGE.masque_motif(r'"invitation_hash":"[0-9a-f]{64}"', '"invitation_hash":"<empreinte>"')


SIGNKEY = 'ed25519:' + base64.b64encode(hashlib.sha256(b'cle de publication du banc').digest()).decode()


class HubEnrol:
    """Hub d'inscription HTTPS : réponses par étape (« claim », « confirm ») ; requêtes notées et
    signatures vérifiées avec la clé annoncée."""

    def __init__(self, conduite, port=0):
        self.c = {k: list(v) if isinstance(v, list) else v for k, v in conduite.items()}
        self.recu, self.pub = [], None
        self.l = socket.socket()
        self.l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.l.bind(('127.0.0.1', port))
        self.l.listen(16)
        self.port = self.l.getsockname()[1]
        self.ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.ctx.load_cert_chain(PKI['cert'], PKI['key'])
        threading.Thread(target=self.boucle, daemon=True).start()

    def boucle(self):
        while True:
            try:
                c, _ = self.l.accept()
            except OSError:
                return
            threading.Thread(target=self.client, args=(c,), daemon=True).start()

    def client(self, c):
        try:
            c = self.ctx.wrap_socket(c, server_side=True)
            c.settimeout(20)
            d = b''
            while b'\r\n\r\n' not in d:
                x = c.recv(65536)
                if not x:
                    return
                d += x
            tete, _, corps = d.partition(b'\r\n\r\n')
            h = {}
            for l in tete.split(b'\r\n')[1:]:
                k, _, v = l.partition(b':')
                h[k.strip().lower().decode()] = v.strip().decode()
            while len(corps) < int(h.get('content-length', 0)):
                corps += c.recv(65536)
            ligne = tete.split(b'\r\n')[0].decode()
            chemin = ligne.split(' ')[1]
            etape = 'confirm' if chemin.endswith('/confirm') else 'claim'
            v = json.loads(corps) if corps else None
            if isinstance(v, dict) and 'station_pub' in v:
                self.pub = v['station_pub']
                v['station_pub'] = '<station_pub>'
            sig = None
            try:
                from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey
                k = Ed25519PublicKey.from_public_bytes(base64.b64decode(self.pub[8:]))
                m = f'rtkc-pairing-v1 POST {chemin} {h["x-pairing-time"]} {hashlib.sha256(corps).hexdigest()}'
                k.verify(base64.b64decode(h['x-pairing-signature']), m.encode())
                sig = abs(int(h['x-pairing-time']) - time.time()) <= 120
            except Exception:
                sig = False
            self.recu.append((ligne, sorted(h), v, sig))
            rep = self.c[etape].pop(0) if len(self.c[etape]) > 1 else self.c[etape][0]
            if callable(rep):
                rep = rep(self)
            code, b = rep
            b = b if isinstance(b, bytes) else json.dumps(b).encode()
            c.sendall(b'HTTP/1.1 %d X\r\ncontent-type: application/json\r\ncontent-length: %d\r\nconnection: close\r\n\r\n'
                      % (code, len(b)) + b)
        except (OSError, ssl.SSLError, ValueError):
            pass
        finally:
            try:
                c.close()
            except OSError:
                pass

    def fin(self):
        try:
            self.l.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.l.close()


def invitation(port, **kw):
    i = {'id': 'inv-1', 'station_id': 'st-1', 'pipeline': 'base', 'mountpoint': 'MP1',
         'url': f'https://127.0.0.1:{port}', 'ca_pem': PKI['ac'],
         'secret': base64.b64encode(b'\x07' * 32).decode()}
    i.update(kw)
    return i


def recu(i, **kw):
    r = {'state': 'claimed', 'station_id': i['station_id'], 'invitation_id': i['id'],
         'hub': {'mountpoint': i['mountpoint'], 'ca_pem': i['ca_pem'], 'update_signing_key': SIGNKEY,
                 'token': 'st1.abc.def', 'url': i['url']}}
    r.update(kw)
    return r


def inscription(nom, conduite, inv=None, prep=None, attempts=None, mode=0o600, cfg=CONFIG, repete=1, croise=None):
    """Lance `--enroll-invitation` (repete fois, mêmes fichiers) ; croise : le premier passage est fait
    par l'autre implémentation (reprise d'un journal écrit par elle)."""
    if SEULS and nom not in SEULS:
        return
    res = {}
    port = 0
    for qui in 'RC':
        hub = HubEnrol(conduite, port)
        port = hub.port
        d = f'{RACINE}/{qui}/{nom}'
        os.makedirs(d + '/etc')
        with open(d + '/etc/station.toml', 'w') as f:
            f.write(cfg)
        i = (inv or invitation)(hub.port) if callable(inv) or inv is None else inv
        if callable(i):
            i = i(hub.port)
        with open(d + '/inv.json', 'w') as f:
            f.write(json.dumps(i) if isinstance(i, dict) else i)
        os.chmod(d + '/inv.json', mode)
        if prep:
            prep(d)
        args = ['--enroll-invitation', f'{d}/inv.json', '-c', f'{d}/etc/station.toml']
        if attempts:
            args += ['--enroll-attempts', attempts]
        sorties = []
        for k in range(repete):
            q = qui
            if croise and k == 0:
                q = 'C' if qui == 'R' else 'R'
            rc, out, err = lancer(q, args, d, timeout=120)
            logs, out, err = journaux(out, err)
            sorties.append((rc, masquer(out), masquer(err), [tuple(masquer(x) for x in l) for l in logs]))
        res[qui] = (sorties, [(a, b, json.loads(masquer(json.dumps(c))), e) for a, b, c, e in hub.recu], arbre(d))
        hub.fin()
    cmp_n = servi(nom, res)
    for i, what in enumerate(('passages', 'requêtes', 'fichiers')):
        cmp_n(f'{nom} [{what}]', res['R'][i], res['C'][i])


def inscriptions():
    pki()
    ok = {'claim': [lambda h: (200, recu(invitation(h.port)))], 'confirm': [(200, {'state': 'confirmed'})]}
    inscription('ins-ok', ok)
    inscription('ins-ok-relance', ok, repete=2)
    inscription('ins-confirm-500', {'claim': ok['claim'], 'confirm': [(500, {}), (200, {'state': 'confirmed'})]}, repete=2)
    inscription('ins-confirm-faux', {'claim': ok['claim'], 'confirm': [(200, {'state': 'nope'})]})
    inscription('ins-403', {'claim': [(403, {'error': 'non'})], 'confirm': [(200, {})]})
    inscription('ins-503', {'claim': [(503, {})], 'confirm': [(200, {})]})
    inscription('ins-429-2', {'claim': [(429, {}), lambda h: (200, recu(invitation(h.port)))],
                              'confirm': [(200, {'state': 'confirmed'})]}, attempts='2')
    inscription('ins-illisible', {'claim': [(200, b'{pas du json')], 'confirm': [(200, {})]})
    inscription('ins-grand', {'claim': [(200, b' ' * 40000)], 'confirm': [(200, {})]})
    inscription('ins-recu-faux', {'claim': [lambda h: (200, recu(invitation(h.port), station_id='autre'))],
                                  'confirm': [(200, {})]})
    inscription('ins-recu-ac', {'claim': [lambda h: (200, recu(invitation(h.port), hub={'mountpoint': 'MP1',
                                                                                           'ca_pem': 'x'}))],
                                'confirm': [(200, {})]})
    inscription('ins-recu-jeton', {'claim': [lambda h: (200, recu(invitation(h.port), hub={
        'mountpoint': 'MP1', 'ca_pem': PKI['ac'], 'update_signing_key': SIGNKEY, 'token': 'xx'}))], 'confirm': [(200, {})]})
    inscription('ins-non-prive', ok, mode=0o644)
    inscription('ins-chaine', ok, inv=lambda p: invitation(p, pipeline='autre'))
    inscription('ins-id', ok, inv=lambda p: invitation(p, id='a b'))
    inscription('ins-secret', ok, inv=lambda p: invitation(p, secret='AAAA'))
    inscription('ins-secret-b64', ok, inv=lambda p: invitation(p, secret='!!!!'))
    inscription('ins-http', ok, inv=lambda p: invitation(p, url=f'http://127.0.0.1:{p}'))
    inscription('ins-url', ok, inv=lambda p: invitation(p, url='https://exemple'))
    inscription('ins-champ', ok, inv=lambda p: dict(invitation(p), plus=1))
    inscription('ins-manque', ok, inv=lambda p: {k: v for k, v in invitation(p).items() if k != 'secret'})
    inscription('ins-json', ok, inv='{"id":')
    inscription('ins-deja', ok, cfg=CONFIG + '[[hub]]\nurl = "https://h.example"\ntoken_file = "secrets/t"\n')
    inscription('ins-config', ok, cfg='[station]\nname = "x"\n')
    inscription('ins-ac-vide', ok, inv=lambda p: invitation(p, ca_pem='pas un certificat'))
    inscription('ins-ac', ok, inv=lambda p: invitation(p, ca_pem='-----BEGIN CERTIFICATE-----\nAAAA\n-----END CERTIFICATE-----\n'))
    s = socket.socket()
    s.bind(('127.0.0.1', 0))
    ferme = s.getsockname()[1]
    s.close()
    inscription('ins-injoignable', ok, inv=lambda p: invitation(ferme))
    inscription('ins-journal-autre', ok,
                prep=ecrire('etc/secrets/enrollment-inv-1.json',
                            '{"schema":1,"invitation_hash":"00","pkcs8":"","expected_config":"","binding":null,"confirmed":false}',
                            0o600))
    inscription('ins-reprise-croisee', {'claim': ok['claim'], 'confirm': [(500, {}), (200, {'state': 'confirmed'})]},
                repete=2, croise=True)


# ---- Récepteur : --apply-profile, --diff-profile, --restore-profile ----------------------------------
def fletcher(b):
    a = c = 0
    for x in b:
        a = (a + x) & 255
        c = (c + a) & 255
    return bytes([a, c])


def ubx(cls, i, p):
    f = bytes([cls, i, len(p) & 255, len(p) >> 8]) + p
    return b'\xb5\x62' + f + fletcher(f)


def ksize(k):
    return {1: 1, 2: 1, 3: 2, 4: 4, 5: 8}.get((k >> 28) & 7, 0)


def crc24q(b):
    crc = 0
    for x in b:
        crc ^= x << 16
        for _ in range(8):
            crc <<= 1
            if crc & 0x1000000:
                crc ^= 0x1864CFB
    return crc & 0xFFFFFF


def rtcm(t):
    p = bytes([t >> 4, (t & 15) << 4]) + bytes(10)
    f = bytes([0xD3, 0, len(p)]) + p
    c = crc24q(f)
    return f + bytes([c >> 16, (c >> 8) & 255, c & 255])


class Faux:
    """Faux récepteur scripté (u-blox, Unicore ou Septentrio), identique pour le Rust et le C : en
    TCP sur 127.0.0.1 (connexions successives, configuration gardée) ou sur un pseudo-terminal.
    Conduite : valeurs initiales, clés inconnues, refus ou silence à la n-ième commande, VALGET
    muet, bruit avant les réponses, sortie émise une seconde après la dernière commande (puis
    liaison fermée)."""

    def __init__(self, c, pty=False, port=0, retenu=False):
        self.c, self.values, self.n_set, self.n_cmd, self.recu = c, dict(c.get('values', {})), 0, 0, []
        self.unknown = set(c.get('unknown', ()))
        self.derniere, self.fini = None, False
        self.connexions = 0
        # retenu : le pseudo-terminal existe, mais ne parle qu'au départ donné (Station prête).
        self.depart = threading.Event()
        if not retenu:
            self.depart.set()
        if pty:
            import tty
            self.maitre, esclave = os.openpty()
            self.chemin = os.ttyname(esclave)
            tty.setraw(esclave)
            if c.get('garde'):
                self.esclave = esclave
            else:
                os.close(esclave)
            self.fil = threading.Thread(target=self.pty, daemon=True)
            self.fil.start()
        else:
            self.l = socket.socket()
            self.l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            self.l.bind(('127.0.0.1', port))
            self.l.listen(8)
            self.port = self.l.getsockname()[1]
            self.fil = threading.Thread(target=self.tcp, daemon=True)
            self.fil.start()

    def tcp(self):
        self.l.settimeout(0.05)
        while True:
            try:
                s, _ = self.l.accept()
            except socket.timeout:
                if self.fini:
                    return
                continue
            except OSError:
                return

            def rd(t, s=s):
                s.settimeout(t)
                try:
                    return s.recv(4096)
                except socket.timeout:
                    return None
                except OSError:
                    return b''

            def wr(b, s=s):
                try:
                    s.sendall(b)
                except OSError:
                    pass
            self.session(rd, wr)
            try:
                s.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            s.close()

    def pty(self):
        import select

        def rd(t):
            try:
                r, _, _ = select.select([self.maitre], [], [], t)
            except (OSError, ValueError):
                return b''
            if not r:
                return None
            try:
                return os.read(self.maitre, 4096)
            except OSError:
                return b''

        def wr(b):
            try:
                os.write(self.maitre, b)
            except OSError:
                pass
        self.depart.wait()
        while True:
            # Avant l'ouverture par la station, la lecture du maître rend EIO : attendre.
            d = rd(0.05)
            if self.fini:
                return
            if d == b'':
                time.sleep(0.05)
                continue
            if d is None:
                if self.c['kind'] == 'flux':
                    # port ouvert par la station : le flux part, puis le maître se ferme (EIO)
                    self.session(rd, wr)
                    os.close(self.maitre)
                    return
                continue
            self.recu.append(d)
            self.session(rd, wr, d)
            if not self.c.get('plusieurs'):
                return
            # plusieurs ouvertures successives du port (aperçu, envoi, retour arrière)

    def sortie(self, wr):
        out = bytes(range(7)) + b'$GPGGA,bruit*00\r\n'
        for t in self.c.get('sortie', []):
            out += rtcm(t) * 2
        for _ in range(self.c.get('rawx', 0)):
            out += ubx(2, 0x15, bytes(16))
        for _ in range(self.c.get('sfrbx', 0)):
            out += ubx(2, 0x13, bytes(8))
        wr(out)

    def session(self, rd, wr, buf=b''):
        self.connexions += 1
        if self.c['kind'] == 'flux':
            # Flux fixe à chaque connexion (détection, moyenne), puis fermeture après « garde » s.
            d = self.c.get('donnees', b'')
            if callable(d):
                d = d(self.connexions)
            wr(d)
            fin = time.time() + self.c.get('garde', 0.2)
            while time.time() < fin and not self.fini:
                x = rd(0.05)
                if x == b'':
                    return
                if x:
                    self.recu.append(x)
            return
        attente, depuis = False, time.time()
        while True:
            if buf:
                buf = self.traiter(buf, wr)
                if self.derniere is not None:
                    attente = 'sortie' in self.c or 'rawx' in self.c
                    self.derniere = None
            d = rd(0.05)
            if d is None:
                if self.fini:
                    return
                if attente and time.time() - depuis >= 1.0:
                    self.sortie(wr)
                    time.sleep(0.2)
                    return
                continue
            depuis = time.time()
            if d == b'':
                return
            self.recu.append(d)
            buf += d

    def bruit(self):
        return self.c.get('bruit', b'')

    def traiter(self, buf, wr):
        kind = self.c['kind']
        if kind == 'ublox':
            while True:
                i = buf.find(b'\xb5\x62')
                if i < 0:
                    return b''
                buf = buf[i:]
                if len(buf) < 8:
                    return buf
                n = buf[4] | buf[5] << 8
                if len(buf) < 8 + n:
                    return buf
                f, buf = buf[:8 + n], buf[8 + n:]
                if fletcher(f[2:6 + n]) != f[6 + n:]:
                    continue
                p = f[6:6 + n]
                if f[2:4] == b'\x06\x8b' and not self.c.get('valget_muet'):
                    keys = [int.from_bytes(p[4 + 4 * k:8 + 4 * k], 'little') for k in range((n - 4) // 4)]
                    if any(k in self.unknown for k in keys):
                        wr(self.bruit() + ubx(5, 0, b'\x06\x8b'))
                    else:
                        o = bytes([1, p[1], 0, 0])
                        for k in keys:
                            v = self.values.get(k, 0)
                            o += k.to_bytes(4, 'little') + (v & (2 ** 64 - 1)).to_bytes(8, 'little')[:ksize(k)]
                        wr(self.bruit() + ubx(6, 0x8b, o))
                elif f[2:4] == b'\x06\x8a':
                    idx = self.n_set
                    self.n_set += 1
                    if idx >= self.c.get('muet', 1 << 30):
                        continue
                    items, q, ok = [], p[4:], True
                    while q:
                        k = int.from_bytes(q[:4], 'little')
                        z = ksize(k)
                        if len(q) < 4 + z or z == 0 or k in self.unknown:
                            ok = False
                            break
                        items.append((k, int.from_bytes(q[4:4 + z], 'little')))
                        q = q[4 + z:]
                    if idx == self.c.get('refus') or not ok:
                        wr(self.bruit() + ubx(5, 0, b'\x06\x8a'))
                        continue
                    if not self.c.get('ment'):
                        self.values.update(items)
                    wr(self.bruit() + ubx(5, 1, b'\x06\x8a'))
                    self.derniere = idx
        while b'\r\n' in buf:
            l, buf = buf.split(b'\r\n', 1)
            idx = self.n_cmd
            self.n_cmd += 1
            if idx >= self.c.get('muet', 1 << 30):
                continue
            if kind == 'unicore':
                if idx == self.c.get('refus'):
                    wr(self.bruit() + b'$command,' + l + b',response: PARSING FAILD NO MATCHING FUNC  *43\r\n')
                else:
                    wr(self.bruit() + b'$command,' + l + b',response: OK*7C\r\n')
            else:
                nom = l.split(b',')[0].strip()
                if nom in (b'login', b'lgi'):
                    if self.c.get('login_refus'):
                        wr(b'USB1> $R? login: Invalid user name or password ' + l.split(b',')[-1] + b'\r\n')
                    else:
                        wr(b'USB1> $R: ' + l + b'\r\n')
                elif idx == self.c.get('refus'):
                    wr(self.bruit() + b'$R? ' + nom + b': ' + self.c.get('refus_texte', b'Argument invalid!') + b'\r\n')
                else:
                    wr(self.bruit() + b'USB1> $R: ' + l + b'\r\n  ' + nom + b', ok\r\nUSB1>')
            self.derniere = idx
        return buf

    def fin(self):
        self.fini = True
        self.depart.set()
        self.fil.join(5)
        try:
            self.l.close()
        except (OSError, AttributeError):
            pass
        for x in ('maitre', 'esclave'):
            try:
                os.close(getattr(self, x))
            except (OSError, AttributeError):
                pass


def masquer_rx(t):
    t = re.sub(r'\((\d+) ms\)', '(<n> ms)', t)
    t = re.sub(r'sortie lue \d+ s', 'sortie lue <n> s', t)
    t = re.sub(r'/dev/pts/\d+', '/dev/pts/<n>', t)
    t = re.sub(r'(python3?) \(\d+\)', r'\1 (<pid>)', t)
    t = re.sub(r"thread 'main' \(\d+\)", "thread 'main' (<pid>)", t)
    return t


def sequence(nom, conduite, etapes, prep=None, pty=False, libre=()):
    """Étapes lancées dans le même dossier contre le même faux récepteur (un par implémentation) :
    « @P » est remplacé par le port TCP du faux, « @T » par son pseudo-terminal, « @B » par la
    dernière sauvegarde ubx-config-avant-….json. libre : étapes dont seul le code est comparé
    (écart voulu sur le texte)."""
    if SEULS and nom.split(':')[0] not in SEULS:
        return
    res = {}
    for qui in 'RC':
        d = f'{RACINE}/{qui}/{nom}'
        os.makedirs(d)
        if prep:
            prep(d)
        f = Faux(conduite, pty) if conduite else None
        r = []
        for args, stdin in etapes:
            sv = sorted(x for x in os.listdir(d) if x.startswith('ubx-config-avant-'))
            a = [x.replace('@D', d).replace('@P', str(f.port if f and not pty else 0))
                 .replace('@T', f.chemin if f and pty else '').replace('@B', sv[-1] if sv else 'aucune.json')
                 for x in args]
            rc, out, err = lancer(qui, a, d, stdin)
            logs, out, err = journaux(out, err)
            r.append((rc, masquer_rx(masquer(out)), masquer_rx(masquer(err)), logs))
        time.sleep(0.1)
        recu = b''.join(f.recu) if f else b''
        if f:
            f.fin()
        res[qui] = (r, recu, arbre(d))
    cmp_n = servi(nom, res)
    for k, (a, b) in enumerate(zip(res['R'][0], res['C'][0])):
        for i, what in enumerate(('code', 'sortie', 'erreurs', 'journal')):
            if k in libre and i:
                continue
            cmp_n(f'{nom} étape {k} [{what}]', a[i], b[i])
    cmp_n(f'{nom} [octets reçus par le récepteur]', res['R'][1], res['C'][1])
    cmp_n(f'{nom} [fichiers]', res['R'][2], res['C'][2])


UBX_SORTIE = {'kind': 'ublox', 'sortie': [1005, 1077, 1087, 1097, 1127, 1230]}
LOGIN = 'login, base, motdepasse-1\n'


def recepteurs():
    q = sequence
    T = ['--tcp', '127.0.0.1:@P', '-c', '@D/s.toml']
    q('ublox-chaine', UBX_SORTIE, [
        (['--diff-profile', 'x20p'] + T, b''),
        (['--apply-profile', 'x20p'] + T, b'non\n'),
        (['--apply-profile', 'x20p'] + T, b' oui \n'),
        (['--diff-profile', 'x20p'] + T, b''),
        (['--apply-profile', 'x20p', '--yes'] + T, b''),
        (['--apply-profile', 'x20p', '--yes', '--persist'] + T, b''),
        (['--restore-profile', '@B', '--yes'] + T, b''),
        (['--restore-profile', '@B'] + T, b''),
        (['--diff-profile', 'x20p'] + T, b''),
        (['--restore-profile', '@B', '--persist'] + T, b'oui\n'),
    ], ecrire('s.toml', CONFIG))
    q('ublox-position', UBX_SORTIE, [(['--apply-profile', 'f9p', '--yes', '--port', 'usb'] + T, b'')],
      ecrire('s.toml', CONFIG))
    q('ublox-manque', {'kind': 'ublox', 'sortie': [1077, 4094]},
      [(['--apply-profile', 'x20p', '--yes'] + T, b'')], ecrire('s.toml', CONFIG))
    q('ublox-rien', {'kind': 'ublox', 'sortie': []}, [(['--apply-profile', 'x20p', '--yes'] + T, b'')])
    q('ublox-brut', {'kind': 'ublox', 'rawx': 3, 'sfrbx': 2},
      [(['--apply-profile', 'x20p_brut', '--yes'] + T, b'')])
    q('ublox-brut-sans-sfrbx', {'kind': 'ublox', 'rawx': 1, 'sortie': [1005]},
      [(['--apply-profile', 'ublox_brut', '--yes'] + T, b'')])
    q('ublox-brut-vide', {'kind': 'ublox', 'sortie': [1077]}, [(['--apply-profile', 'ublox_brut', '--yes'] + T, b'')])
    q('ublox-refus', {'kind': 'ublox', 'refus': 0}, [(['--apply-profile', 'x20p', '--yes'] + T, b'')])
    q('ublox-refus-grave', {'kind': 'ublox', 'refus': 0},
      [(['--apply-profile', 'x20p', '--yes', '--persist'] + T, b'')])
    q('ublox-muet', {'kind': 'ublox', 'muet': 0}, [(['--apply-profile', 'x20p', '--yes'] + T, b'')])
    q('ublox-valget-muet', {'kind': 'ublox', 'valget_muet': True}, [(['--diff-profile', 'x20p'] + T, b'')])
    q('ublox-inconnues', {'kind': 'ublox', 'unknown': [0x40030003, 0x20030001]}, [
        (['--diff-profile', 'x20p'] + T, b''),
        (['--apply-profile', 'x20p', '--yes'] + T, b'')], ecrire('s.toml', CONFIG))
    q('ublox-bruit', dict(UBX_SORTIE, bruit=b'\xb5\x62\x05\x01\x02\x00\x06\x8a\x00\x00\xd3\x00\x13$GNGGA,x\r\n'),
      [(['--apply-profile', 'x20p', '--yes'] + T, b'')])
    q('ublox-ment', {'kind': 'ublox', 'ment': True}, [
        (['--apply-profile', 'x20p'] + T, b'oui'),
        (['--restore-profile', '@B', '--yes'] + T, b'')])
    q('ublox-abandon-eof', {'kind': 'ublox'}, [(['--apply-profile', 'x20p'] + T, b'')])
    q('ublox-abandon-utf8', {'kind': 'ublox'}, [(['--apply-profile', 'x20p'] + T, b'\xffoui\n')])
    q('ublox-restore-refus', {'kind': 'ublox', 'refus': 1, 'values': {0x30210001: 250}}, [
        (['--apply-profile', 'x20p', '--yes'] + T, b''),
        (['--restore-profile', '@B', '--yes'] + T, b'')])
    q('ublox-restore-abandon', {'kind': 'ublox', 'sortie': [1077]}, [
        (['--apply-profile', 'x20p', '--yes'] + T, b''),
        (['--restore-profile', '@B'] + T, b'non\n')])
    un = {'kind': 'unicore', 'sortie': [1005, 1074, 1077, 1084, 1087, 1094, 1097, 1124, 1127]}
    q('unicore-ok', un, [(['--apply-profile', 'um980', '--yes'] + T, b'')], ecrire('s.toml', CONFIG))
    q('unicore-leve', dict(un, sortie=[1077, 1087, 1097, 1127]), [(['--apply-profile', 'um980', '--yes'] + T, b'')])
    q('unicore-refus', dict(un, refus=2, bruit=b'\xd3\x00\x05\x01'), [(['--apply-profile', 'um980', '--yes'] + T, b'')])
    q('unicore-muet', dict(un, muet=1), [(['--apply-profile', 'um980', '--yes', '--persist'] + T, b'')])
    q('unicore-diff', un, [(['--diff-profile', 'um980'] + T, b'')])
    se = {'kind': 'septentrio', 'sortie': [1005, 1077, 1087, 1097, 1127, 1230]}
    q('septentrio-ok', se, [(['--apply-profile', 'mosaic', '--yes'] + T, b'')], ecrire('s.toml', CONFIG))
    q('septentrio-login', se, [(['--apply-profile', 'mosaic', '--yes', '--port', 'usb2'] + T, b'')],
      plusieurs(ecrire('s.toml', CONFIG), ecrire('secrets/septentrio-login', LOGIN, 0o600)))
    q('septentrio-login-refus', dict(se, login_refus=True), [(['--apply-profile', 'mosaic', '--yes'] + T, b'')],
      plusieurs(ecrire('s.toml', CONFIG), ecrire('secrets/septentrio-login', LOGIN, 0o600)))
    q('septentrio-refus', dict(se, refus=3), [(['--apply-profile', 'mosaic', '--yes'] + T, b'')])
    q('septentrio-abandon', se, [(['--apply-profile', 'mosaic'] + T, b'non\n')])
    # Erreurs avant ou pendant l'ouverture de la liaison.
    s = scenario
    s('rx-modele', ['--apply-profile', 'zed', '--tcp', '127.0.0.1:1'])
    s('rx-port', ['--diff-profile', 'x20p', '--port', 'com9', '--tcp', '127.0.0.1:1'])
    s('rx-cfg-faux', ['--apply-profile', 'x20p', '-c', '@D/s.toml', '--tcp', '127.0.0.1:1'], ecrire('s.toml', 'x = = 1'),
      tete=True)
    s('rx-sans-serie', ['--apply-profile', 'x20p', '-c', '@D/s.toml'], ecrire('s.toml', CONFIG))
    s('rx-cfg-absente', ['--diff-profile', 'x20p', '-c', '@D/absent.toml'])
    s('rx-serie-cfg', ['--diff-profile', 'x20p', '-c', '@D/s.toml'],
      ecrire('s.toml', CONFIG.replace('kind = "tcp"\naddress = "127.0.0.1:5015"',
                                      'kind = "serial"\ndevice = "/dev/absent-scl"')))
    s('rx-deux', ['--apply-profile', 'x20p', '--device', '/dev/null', '--tcp', '127.0.0.1:1'])
    s('rx-device-relatif', ['--apply-profile', 'x20p', '--device', 'tty0'])
    s('rx-device-double', ['--diff-profile', 'x20p', '--device', '/a', '--device', '/b'])
    s('rx-restore-device', ['--restore-profile', 'x.json', '--device', 'x'])
    s('rx-fichier', ['--diff-profile', 'x20p', '--device', '@D/f'], ecrire('f', 'x'))
    s('rx-dossier', ['--diff-profile', 'x20p', '--device', '@D'])
    s('rx-ferme', ['--diff-profile', 'x20p', '--tcp', '127.0.0.1:1'])
    s('rx-sans-port', ['--diff-profile', 'x20p', '--tcp', 'nulle-part'])
    s('rx-port-faux', ['--diff-profile', 'x20p', '--tcp', 'localhost:abc'])
    s('rx-port-grand', ['--diff-profile', 'x20p', '--tcp', '127.0.0.1:70000'])
    s('rx-nom', ['--diff-profile', 'x20p', '--tcp', 'hote.invalid:5015'])
    s('rx-localhost-ferme', ['--diff-profile', 'x20p', '--tcp', 'localhost:1'])
    s('rx-v6-ferme', ['--diff-profile', 'x20p', '--tcp', '[::1]:1'])
    s('rx-login-faux', ['--apply-profile', 'mosaic', '-c', '@D/s.toml', '--tcp', '127.0.0.1:1'],
      plusieurs(ecrire('s.toml', CONFIG), ecrire('secrets/septentrio-login', 'seul\n', 0o600)))
    s('rx-login-lisible', ['--apply-profile', 'mosaic', '-c', '@D/s.toml', '--tcp', '127.0.0.1:1'],
      plusieurs(ecrire('s.toml', CONFIG), ecrire('secrets/septentrio-login', LOGIN, 0o640)))
    s('rx-login-ublox', ['--apply-profile', 'x20p', '-c', '@D/s.toml', '--tcp', '127.0.0.1:1'],
      plusieurs(ecrire('s.toml', CONFIG), ecrire('secrets/septentrio-login', LOGIN, 0o600)))
    # Sauvegardes illisibles (--restore-profile).
    bon = {'kind': 'ublox_config_backup', 'at_utc': '2026-01-01T00:00:00Z', 'device': '/dev/x',
           'values': [{'key': 0x30210001, 'name': 'CFG-RATE-MEAS', 'value': 1000}]}
    s('rs-absente', ['--restore-profile', '@D/absent.json', '--tcp', '127.0.0.1:1'])
    s('rs-dossier', ['--restore-profile', '@D', '--tcp', '127.0.0.1:1'])
    s('rs-genre', ['--restore-profile', '@D/b.json', '--tcp', '127.0.0.1:1'],
      ecrire('b.json', json.dumps(dict(bon, kind='x'))))
    s('rs-vide', ['--restore-profile', '@D/b.json', '--tcp', '127.0.0.1:1'],
      ecrire('b.json', json.dumps(dict(bon, values=[]))))
    s('rs-cle', ['--restore-profile', '@D/b.json', '--tcp', '127.0.0.1:1'],
      ecrire('b.json', json.dumps(dict(bon, values=[{'key': 0x70000001, 'name': 'x', 'value': 1}]))))
    s('rs-ferme', ['--restore-profile', '@D/b.json', '--tcp', '127.0.0.1:1'], ecrire('b.json', json.dumps(bon)))
    s('rs-ferme-grave', ['--restore-profile', '@D/b.json', '--persist', '--tcp', '127.0.0.1:1'],
      ecrire('b.json', json.dumps(bon)))
    s('rs-sans-serie', ['--restore-profile', '@D/b.json', '-c', '@D/s.toml'],
      plusieurs(ecrire('b.json', json.dumps(bon)), ecrire('s.toml', CONFIG)))
    # Écart voulu : le texte de serde_json n'est pas reproduit (code comparé).
    for i, t in enumerate(['', '{', '[]', '{"kind":"ublox_config_backup"}', json.dumps(dict(bon, extra=1))]):
        q(f'rs-json-{i}', None, [(['--restore-profile', '@D/b.json', '--tcp', '127.0.0.1:1'], b'')],
          ecrire('b.json', t), libre=(0,))
    # Pseudo-terminal (--device).
    q('pty-diff', {'kind': 'ublox'}, [(['--diff-profile', 'x20p', '--device', '@T', '--baud', '9600'], b'')], pty=True)
    q('pty-unicore-refus', {'kind': 'unicore', 'refus': 0},
      [(['--apply-profile', 'um980', '--yes', '--device', '@T'], b'')], pty=True)
    q('pty-occupe', {'kind': 'ublox', 'garde': True}, [(['--diff-profile', 'x20p', '--device', '@T'], b'')], pty=True)
    q('pty-force', {'kind': 'ublox', 'garde': True},
      [(['--diff-profile', 'x20p', '--device', '@T', '--force'], b'')], pty=True)


# ---- Récepteur depuis l'assistant : /api/setup/detect, survey, receiver/* ---------------------------------
class Bits:
    def __init__(self):
        self.v, self.n = 0, 0

    def u(self, x, n):
        self.v = (self.v << n) | (x & ((1 << n) - 1))
        self.n += n

    def octets(self):
        r = (8 - self.n % 8) % 8
        return (self.v << r).to_bytes((self.n + r) // 8, 'big')


def rtcm_1005(x, y, z, sid=12):
    b = Bits()
    for v, n in ((1005, 12), (sid, 12), (0, 6), (7, 4)):
        b.u(v, n)
    b.u(round(x * 1e4), 38)
    b.u(0, 2)
    b.u(round(y * 1e4), 38)
    b.u(0, 2)
    b.u(round(z * 1e4), 38)
    p = b.octets()
    f = bytes([0xD3, len(p) >> 8, len(p) & 255]) + p
    c = crc24q(f)
    return f + bytes([c >> 16, (c >> 8) & 255, c & 255])


def nav_pvt(lat, lon, h):
    p = bytearray(92)
    p[20], p[21] = 3, 1
    p[24:28] = round(lon * 1e7).to_bytes(4, 'little', signed=True)
    p[28:32] = round(lat * 1e7).to_bytes(4, 'little', signed=True)
    p[32:36] = round(h * 1000).to_bytes(4, 'little', signed=True)
    return ubx(1, 7, bytes(p))


def gga_ligne(lat, lon, alt, sep, q=1):
    def dm(v, w):
        a = abs(v)
        d = int(a)
        return f'{d:0{w}d}{(a - d) * 60:07.4f}'
    body = (f'GPGGA,120000.00,{dm(lat, 2)},{"N" if lat >= 0 else "S"},{dm(lon, 3)},{"E" if lon >= 0 else "W"},'
            f'{q},12,0.8,{alt},M,{sep},M,,')
    c = 0
    for x in body.encode():
        c ^= x
    return f'${body}*{c:02X}\r\n'.encode()


def crc16x(b):
    c = 0
    for x in b:
        c ^= x << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c


def sbf_bloc(ident, corps):
    corps = corps + bytes((-(len(corps) + 8)) % 4)
    q = ident.to_bytes(2, 'little') + (len(corps) + 8).to_bytes(2, 'little') + corps
    return b'$@' + crc16x(q).to_bytes(2, 'little') + q


POS = [(4597000.1234 + k * 0.01, 403000.5678 - k * 0.02, 4381000.25 + k * 0.015) for k in range(7)]
FLUX_1005 = b''.join(rtcm(1077) + rtcm_1005(*p) for p in POS)
FLUX_MSM = rtcm(1077) * 3 + rtcm(1087) + b'$GPGSV,x*00\r\n' * 2
FLUX_GGA = b''.join(gga_ligne(45.123456 + k * 1e-6, 5.987654, 312.4 + k / 10, 48.2) for k in range(5))
FLUX_PVT = b''.join(nav_pvt(45.1 + k * 1e-7, 5.9, 300.0 + k) + ubx(2, 0x15, bytes(16)) for k in range(4))
def pvt_geodetic(lat, lon, h):
    import struct
    corps = bytes(6) + bytes([4, 0]) + struct.pack('<ddd', lat, lon, h) + bytes(40)
    return sbf_bloc(4007, corps)


FLUX_SBF = b''.join(sbf_bloc(4027, bytes(40)) + pvt_geodetic(0.7853981 + k * 1e-9, 0.1, 250.5) for k in range(3))
RAPIDE = {'kind': 'flux', 'garde': 0}


def masquer_api(t):
    t = re.sub(r'"ms":\d+', '"ms":<n>', t)
    t = re.sub(r'"seconds":\d+\.\d+(e[+-]?\d+)?', '"seconds":<s>', t)
    return masquer_rx(masquer(t))


class Maintenance:
    """Anciennes épreuves de l'assistant, rejouées sur une chaîne suspendue.
    Son entrée correspond au seul faux récepteur auquel la maintenance donne accès."""

    @staticmethod
    def cible(corps):
        if not isinstance(corps, dict):
            return None
        entree = corps.get('input', corps)
        if not isinstance(entree, dict):
            return None
        adresse = entree.get('address') if entree.get('kind') == 'tcp' else entree.get('device')
        if not isinstance(adresse, str):
            return None
        return ('tcp' if entree.get('kind') == 'tcp' else 'serial', adresse.strip())

    def __init__(self, actions, faux, pty, d, port):
        self.port = port
        self.cibles = []
        self.active, self.jeton, self.session = None, None, {}
        for action in actions:
            for a in action.get('ensemble', [action]):
                cible = self.cible(a.get('corps'))
                if cible and cible not in self.cibles:
                    self.cibles.append(cible)
        self.cibles = self.cibles or [('tcp', '127.0.0.1:1')]
        os.makedirs(f'{d}/etc', exist_ok=True)
        with open(f'{d}/etc/station.toml', 'w') as h:
            h.write(f'[station]\nname = "Banc récepteur"\n[api]\nlisten = "127.0.0.1:{port}"\n')
            for i, (genre, adresse) in enumerate(self.cibles):
                # Les séries de refus et de ports absents couvrent plus de quatre entrées.
                chaine, indice = self.emplacement(i)
                if indice == 0:
                    h.write(f'[[pipeline]]\nid = "{chaine}"\nenabled = false\n')
                adresse = adresse.replace('@P', str(faux.port if faux and not pty else 0))
                adresse = adresse.replace('@T', faux.chemin if faux and pty else '')
                cle = 'address' if genre == 'tcp' else 'device'
                h.write(f'[[pipeline.input]]\nkind = "{genre}"\n{cle} = {json.dumps(adresse)}\n')

    @staticmethod
    def emplacement(i):
        groupe, indice = divmod(i, 4)
        return ('base' if groupe == 0 else f'base{groupe + 1}'), indice

    def entetes(self, corps):
        cible = self.cible(corps)
        if cible is None and self.active is None:
            cible = self.cibles[0]
        if cible is not None and cible != self.active:
            if self.jeton:
                st, _, t = requete(self.port, 'POST', '/api/maintenance/close', {'token': self.jeton}, self.session)
                if st != 200:
                    raise RuntimeError(f'fermeture de maintenance : {st} {t}')
            chaine, indice = self.emplacement(self.cibles.index(cible))
            if not self.session:
                self.session = session_ouverte(self.port)
            st, _, t = requete(self.port, 'POST', '/api/maintenance/open',
                               {'pipeline': chaine, 'input': indice}, self.session)
            if st != 200:
                raise RuntimeError(f'ouverture de maintenance : {st} {t}')
            self.jeton = json.loads(t)['token']
            self.active = cible
        return {'X-Setup-Code': self.jeton, **self.session}


def session_ouverte(port):
    """L'entretien demande une session, même en local : refus d'abord, puis premier choix du mot de passe."""
    st, _, t = requete(port, 'POST', '/api/maintenance/open', {'pipeline': 'base'})
    if (st, json.loads(t).get('code')) != (401, 'session_required'):
        raise RuntimeError(f'entretien ouvert sans session : {st} {t}')
    c = http.client.HTTPConnection('127.0.0.1', port, timeout=30)
    try:
        c.request('POST', '/api/login/setup', b'{"password":"motdepasse-du-banc"}', {'Content-Type': 'application/json'})
        r = c.getresponse()
        r.read()
        if r.status != 200:
            raise RuntimeError(f'mot de passe non choisi : {r.status}')
        return {'Cookie': r.getheader('Set-Cookie').split(';')[0]}
    finally:
        c.close()


def verrou_maintenance(maintien):
    """Le verrou historique du code se vérifie désormais sur la maintenance d'une chaîne."""
    chemin = '/api/setup/survey'
    port = maintien.port
    st, _, t = requete(port, 'GET', chemin)
    comparer('sans maintenance, même en local', (403, 'maintenance_closed'), (st, json.loads(t).get('code')))
    jeton = maintien.entetes(None)
    for i in range(7):
        st, _, t = requete(port, 'GET', chemin, entetes={'X-Setup-Code': f'FAUX{i}'})
        attendu = (403, 'setup_code') if i < 5 else (429, 'setup_locked')
        comparer(f'maintenance, jeton faux {i + 1}', attendu, (st, json.loads(t).get('code')))
    st, _, t = requete(port, 'GET', chemin, entetes=jeton)
    comparer('bon jeton pendant le verrou', (200, False), (st, json.loads(t).get('running')))
    st, _, t = requete(port, 'POST', '/api/setup/detect', {'kind': 'tcp', 'address': '127.0.0.1:1'}, jeton)
    comparer('bon jeton, autre port', (403, 'port_not_in_maintenance'), (st, json.loads(t).get('code')))


def sortie_service(nom, r, c, cmp):
    cmp(f'{nom} [SIGTERM puis arrêt du service]', (-15, 0), (r, c))
    return 0, c


def journal_service(nom, r, c, cmp):
    cmp(f'{nom} [annonce uniquement dans le journal du Rust]', (1, 0),
        (sum(l[0] == 'INFO' and l[2].startswith(NOM_RUST + ' : aucune configuration (')
             and l[2].endswith(CODE_JOURNAL) for l in r), sum('assistant sur http' in l[2] for l in c)))
    return [l for l in r if not l[2].endswith(CODE_JOURNAL)], c


def rx_assistant(nom, conduite, actions, pty=False, prep=None, service=False):
    """Assistant autonome (ou station en service avec la maintenance ouverte : service=True), un faux
    récepteur par implémentation. « @P » : port TCP du faux, « @T » : son pseudo-terminal, « @B » :
    dernière sauvegarde ubx-config-avant-….json. Comparés : réponses, journal, octets reçus par le
    faux, fichiers (sauvegardes et identifiant Septentrio du dossier de la configuration)."""
    if SEULS and nom.split(':')[0] not in SEULS:
        return
    res = {}
    for qui in 'RC':
        d = f'{RACINE}/{qui}/{nom}'
        os.makedirs(d)
        if prep:
            prep(d)
        port = socket.socket()
        port.bind(('127.0.0.1', 0))
        lport = port.getsockname()[1]
        port.close()
        e = {k: v for k, v in os.environ.items() if not k.startswith(('RUST_', 'STATION_', 'SCL_'))}
        e['HOME'] = d
        ports_fictifs(e, d)
        f, debut, maintien = None, [], None
        hote = {'Host': f'127.0.0.1:{lport}'}
        if not service and programme_c(qui):
            if conduite:
                f = Faux(conduite, pty, retenu=pty)
            maintien = Maintenance(actions, f, pty, d, lport)
            e['STATION_CONFIG'] = f'{d}/etc/station.toml'
            p = subprocess.Popen(binaire(qui), cwd=d, env=e, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            try:
                service_pret(p, lport)
                if nom == 'rx-refus-login-lisible':
                    with JUGE.controles('accueil sans assistant'):
                        verrou_maintenance(maintien)
                entrees = maintien.entetes(None)
                if f:
                    f.depart.set()
            except Exception:
                if p.poll() is None:
                    p.terminate()
                    p.communicate(timeout=20)
                if f:
                    f.fin()
                raise
            code = None
        elif service:
            s = socket.socket()
            s.bind(('127.0.0.1', 0))
            rxp = s.getsockname()[1]
            s.close()
            os.makedirs(f'{d}/etc', exist_ok=True)
            with open(f'{d}/etc/station.toml', 'w') as h:
                h.write(f'[station]\nname = "Banc récepteur"\n\n[api]\nlisten = "127.0.0.1:{lport}"\n\n'
                        f'[[pipeline]]\nid = "base"\n\n[[pipeline.input]]\nkind = "tcp"\naddress = "127.0.0.1:{rxp}"\n')
            e['STATION_CONFIG'] = f'{d}/etc/station.toml'
            p = subprocess.Popen(binaire(qui) + ['--config', e['STATION_CONFIG']], cwd=d, env=e,
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            fin = time.time() + 60
            while time.time() < fin:
                try:
                    socket.create_connection(('127.0.0.1', lport), timeout=0.2).close()
                    break
                except OSError:
                    time.sleep(0.1)
            o = dict(hote, Origin=f'http://127.0.0.1:{lport}')
            c = http.client.HTTPConnection('127.0.0.1', lport, timeout=30)
            c.request('POST', '/api/login/setup', body=b'{"password":"motdepasse-du-banc"}',
                      headers=dict(o, **{'Content-Type': 'application/json'}))
            r = c.getresponse()
            r.read()
            cookie = re.search(r'rtkc_session=([^;]*);', r.getheader('set-cookie') or '')
            c.close()
            c = http.client.HTTPConnection('127.0.0.1', lport, timeout=30)
            c.request('POST', '/api/maintenance/open', body=b'{"pipeline":"base"}',
                      headers=dict(o, **{'Content-Type': 'application/json',
                                         'Cookie': f'rtkc_session={cookie.group(1) if cookie else ""}'}))
            r = c.getresponse()
            try:
                code = json.loads(r.read())['token']
            except (ValueError, KeyError):
                code = 'AAAAA-AAAAA'
            c.close()
            entrees = {'X-Setup-Code': code, 'Cookie': f'rtkc_session={cookie.group(1) if cookie else ""}'}
            if conduite:
                f = Faux(conduite, pty, port=rxp)
        else:
            e.update({'STATION_LISTEN': f'127.0.0.1:{lport}', 'STATION_CONFIG': f'{d}/etc/station.toml'})
            p = subprocess.Popen(binaire(qui), cwd=d, env=e, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            debut, entrees = acces_du_journal(p, lport, False)
            code = None
            if conduite:
                f = Faux(conduite, pty)
        sorties = []

        def faire(a, code=code, entrees=entrees, f=f, d=d, lport=lport, hote=hote):
            if a.get('fermer'):
                c = http.client.HTTPConnection('127.0.0.1', lport, timeout=30)
                c.request('POST', '/api/maintenance/close', body=json.dumps({'token': code}).encode(),
                          headers=dict(hote, Origin=f'http://127.0.0.1:{lport}',
                                       **{'Content-Type': 'application/json', 'Cookie': entrees.get('Cookie', '')}))
                r = c.getresponse()
                x = ('fermeture', r.status, masquer_api(r.read().decode(errors='replace')))
                c.close()
                return x
            if maintien is not None:
                entrees = maintien.entetes(a.get('corps'))
            h = {**hote, **a.get('h', {}), **acces_action(entrees, a.get('code', 'bon'))}
            m = a.get('m', 'POST')
            if m in ('POST', 'DELETE'):
                h['Origin'] = f'http://127.0.0.1:{lport}'
            corps = a.get('corps')
            if callable(corps):
                corps = corps(d)
            if isinstance(corps, (dict, list)):
                sv = sorted(x for x in os.listdir(f'{d}/etc') if x.startswith('ubx-config-avant-')) \
                    if os.path.isdir(f'{d}/etc') else []
                t = json.dumps(corps).replace('@P', str(f.port if f and not pty else 0)) \
                    .replace('@T', f.chemin if f and pty else '').replace('@B', sv[-1] if sv else 'ubx-config-avant-x.json')
                corps = t.encode()
                h.setdefault('Content-Type', 'application/json')
            fin = time.time() + 40
            while True:
                st, hs, b = requete(lport, m, a['p'], corps, h)
                # attendre la fin d'une moyenne (`running` faux)
                if not a.get('attendre') or '"running":false' in b or time.time() > fin:
                    break
                time.sleep(0.2)
            return (st, hs, masquer_api(b))

        for a in actions:
            if 'pause' in a:
                time.sleep(a['pause'])
            elif 'ensemble' in a:
                # première requête en cours (fil), les suivantes pendant qu'elle attend le récepteur
                r0 = []
                t = threading.Thread(target=lambda: r0.append(faire(a['ensemble'][0])))
                t.start()
                time.sleep(a.get('decalage', 0.5))
                autres = [faire(x) for x in a['ensemble'][1:]]
                t.join(60)
                sorties.extend(r0 + autres)
            else:
                sorties.append(faire(a))
        if service:
            c = http.client.HTTPConnection('127.0.0.1', lport, timeout=30)
            c.request('POST', '/api/maintenance/close', body=json.dumps({'token': code}).encode(),
                      headers=dict(hote, Origin=f'http://127.0.0.1:{lport}',
                                   **{'Content-Type': 'application/json', 'Cookie': entrees.get('Cookie', '')}))
            r = c.getresponse()
            sorties.append(('fermeture', r.status, masquer_api(r.read().decode(errors='replace'))))
            c.close()
            sorties.append(('après fermeture', *requete(lport, 'GET', '/api/setup/survey', None,
                                                        dict(hote, **{'X-Setup-Code': code or ''}))))
        time.sleep(0.1)
        p.terminate()
        try:
            out, err = p.communicate(timeout=20)
        except subprocess.TimeoutExpired:
            p.kill()
            out, err = p.communicate()
        recu = b''.join(f.recu) if f else b''
        if f:
            f.fin()
        logs, out, err = journaux(out.decode(errors='replace'), ''.join(debut) + err.decode(errors='replace'))
        logs = [tuple(masquer_api(x) for x in l) for l in logs if l[1] == 'station_core::setup']
        fichiers = [x for x in arbre(d) if x[0].startswith(('etc/ubx-config', 'etc/secrets/septentrio'))]
        res[qui] = (sorties, logs, recu, fichiers, p.returncode)
    # Le journal de l'ancien assistant est contrôlé à part par journal_service.
    if service or JUGE.actif:
        cmp_n = servi(nom, res)
    else:
        def cmp_n(point, r, c):
            comparer(point, nom_servi(nom, r, c), c)
    for k, (a, b) in enumerate(zip(res['R'][0], res['C'][0])):
        cmp_n(f'{nom} [réponse {k}]', a, b)
    cmp_n(f'{nom} [nombre de réponses]', len(res['R'][0]), len(res['C'][0]))
    if os.environ.get('SCL_VOIR'):
        for x in res['C'][0] + list(res['C'][1:]):
            print(nom, str(x)[:600])
    # Station en service : l'arrêt par SIGTERM (code de sortie) n'est pas le sujet de ce banc.
    for i, what in enumerate(('journal', 'octets reçus par le récepteur', 'fichiers', 'code'), 1):
        if not service and what in ('journal', 'code'):
            outil = journal_service if what == 'journal' else sortie_service
            JUGE.ecart('accueil sans assistant', lambda r, c, cmp: outil(nom, r, c, cmp),
                       f'{nom} [{what}]', res['R'][i], res['C'][i], comparer)
        elif not (service and what == 'code'):
            cmp_n(f'{nom} [{what}]', res['R'][i], res['C'][i])


def recepteurs_assistant():
    a = rx_assistant
    T = {'kind': 'tcp', 'address': '127.0.0.1:@P'}
    S = {'kind': 'serial', 'device': '@T', 'baud': 115200}
    D = '/api/setup/detect'
    V = '/api/setup/survey'
    attendre = {'m': 'GET', 'p': V, 'attendre': True}
    # Corps refusés, codes faux, méthodes (sans récepteur).
    corps = [b'{', b'[]', b'null', b'{"kind":"usb"}', b'{"kind":"tcp"}', b'{"kind":"serial","device":"/x","baud":-1}',
             b'{"kind":"serial","device":"/x","baud":4294967296}', b'{"kind":"serial","device":"/x","baud":1.5}',
             b'{"kind":"tcp","address":1}', b'{"kind":"tcp","kind":"tcp","address":"a"}', b'{"kind":"tcp","address":"x"} x']
    refus = [{'p': D, 'corps': c, 'h': {'Content-Type': 'application/json'}} for c in corps]
    refus += [{'p': D, 'corps': {'kind': 'tcp', 'address': '127.0.0.1:1'}, 'h': {'Content-Type': 'text/plain'}},
              {'p': D, 'corps': {'kind': 'tcp', 'address': '127.0.0.1:1'}, 'code': 'FAUX1'},
              {'m': 'GET', 'p': D}, {'m': 'PUT', 'p': V},
              {'m': 'GET', 'p': V, 'code': 'FAUX2'}, {'m': 'DELETE', 'p': V, 'code': 'FAUX3'},
              {'p': V, 'corps': {'input': {'kind': 'tcp', 'address': 'x:1'}}},
              {'p': V, 'corps': {'input': {'kind': 'tcp', 'address': 'x:1'}, 'seconds': -5}},
              {'p': V, 'corps': {'input': {'kind': 'tcp', 'address': 'x:1'}, 'seconds': 'x'}},
              {'m': 'GET', 'p': V}, {'m': 'HEAD', 'p': V}, {'m': 'DELETE', 'p': V}]
    for op in ('preview', 'apply', 'restore'):
        P = f'/api/setup/receiver/{op}'
        refus += [{'p': P, 'corps': {'input': T}}, {'p': P, 'corps': {'model': 'x20p', 'port': 'usb'}},
                  {'p': P, 'corps': {'input': T, 'model': 'x20p', 'port': 'usb', 'backup': 'b', 'rate_hz': None}},
                  {'p': P, 'corps': {'input': T, 'model': 'x20p', 'port': 'usb', 'backup': 'b', 'persist': None}},
                  {'p': P, 'corps': {'input': T, 'model': 'x20p', 'port': 'usb', 'backup': 'b', 'login': 5}},
                  {'p': P, 'corps': {'input': T, 'model': 'x20p', 'port': 'usb', 'backup': 'b',
                                     'login': {'user': 'u'}}},
                  {'p': P, 'corps': {'input': T, 'model': 'x20p', 'port': 'usb', 'backup': 'b'}, 'code': 'FAUX'},
                  {'m': 'GET', 'p': P}]
    R = '/api/setup/receiver/restore'
    A = '/api/setup/receiver/apply'
    W = '/api/setup/receiver/preview'
    refus += [{'p': R, 'corps': {'input': T, 'backup': n, 'confirm': True}}
              for n in ('b.json', 'ubx-config-avant-../x.json', 'ubx-config-avant-a/b.json', 'ubx-config-avant-x.txt',
                        'ubx-config-avant-a\\b.json', 'ubx-config-avant-..json', 'ubx-config-avant-.json')]
    refus += [{'p': R, 'corps': {'input': T, 'backup': 'ubx-config-avant-x.json'}},
              {'p': A, 'corps': {'input': T, 'model': 'x20p', 'port': 'usb'}},
              {'p': W, 'corps': {'input': T, 'model': 'zed', 'port': 'usb'}},
              {'p': W, 'corps': {'input': T, 'model': 'x20p', 'port': 'com9'}},
              {'p': W, 'corps': {'input': T, 'model': 'um980', 'port': 'usb', 'uart_baud': 115200}},
              {'p': W, 'corps': {'input': T, 'model': 'x20p', 'port': 'uart1', 'uart_baud': 115200}},
              {'p': W, 'corps': {'input': {'kind': 'serial', 'device': '/dev/x', 'baud': 9600}, 'model': 'x20p',
                                 'port': 'usb', 'uart_baud': 115200}},
              {'p': W, 'corps': {'input': {'kind': 'serial', 'device': '/dev/x', 'baud': 9600}, 'model': 'x20p',
                                 'port': 'uart2', 'uart_baud': 12345}},
              {'p': W, 'corps': {'input': T, 'model': 'x20p', 'port': 'usb', 'rate_hz': 0}},
              {'p': W, 'corps': {'input': T, 'model': 'x20p', 'port': 'usb', 'rate_hz': 99}},
              {'p': W, 'corps': {'input': T, 'model': 'mosaic', 'port': 'usb', 'login': {'user': 'a,b', 'password': 'p'}}},
              {'p': W, 'corps': {'input': T, 'model': 'mosaic', 'port': 'usb'}},
              {'p': W, 'corps': {'input': {'kind': 'serial', 'device': '/dev/absent-scl', 'baud': 9600},
                                 'model': 'ublox_brut', 'port': 'uart1', 'rate_hz': 5}},
              {'p': W, 'corps': {'input': {'kind': 'serial', 'device': '/dev/absent-scl', 'baud': 9600},
                                 'model': 'ublox_brut', 'port': 'UART1', 'uart_baud': 115200, 'persist': True}},
              {'p': W, 'corps': {'input': T, 'model': 'um980', 'port': 'usb2', 'rate_hz': 2}},
              {'p': W, 'corps': {'input': T, 'model': 'mosaic', 'port': 'usb', 'persist': True,
                                 'login': {'user': 'base', 'password': 'pw'}}},
              {'p': A, 'corps': {'input': {'kind': 'tcp', 'address': '127.0.0.1:1'}, 'model': 'um980', 'port': 'usb',
                                 'confirm': True}},
              {'p': A, 'corps': {'input': {'kind': 'serial', 'device': '/dev/absent-scl'}, 'model': 'x20p',
                                 'port': 'usb', 'confirm': True}},
              {'p': R, 'corps': {'input': T, 'backup': 'ubx-config-avant-x.json', 'confirm': True}}]
    a('rx-refus', None, refus, prep=ecrire('etc/secrets/septentrio-login', 'seul\n', 0o600))
    a('rx-refus-login-lisible', None, [{'p': W, 'corps': {'input': T, 'model': 'mosaic', 'port': 'usb'}}],
      prep=ecrire('etc/secrets/septentrio-login', LOGIN, 0o644))
    # Détection.
    det = [{'p': D, 'corps': T}]
    a('det-1005', dict(RAPIDE, donnees=FLUX_1005), det)
    a('det-msm', dict(RAPIDE, donnees=FLUX_MSM), det)
    a('det-gga', dict(RAPIDE, donnees=FLUX_GGA + FLUX_MSM), det)
    a('det-nmea', dict(RAPIDE, donnees=FLUX_GGA), det)
    a('det-pvt', dict(RAPIDE, donnees=FLUX_PVT), det)
    a('det-sbf', dict(RAPIDE, donnees=FLUX_SBF), det)
    a('det-ubx', dict(RAPIDE, donnees=ubx(5, 1, b'\x06\x8a') * 3), det)
    a('det-rien', dict(RAPIDE, donnees=b'\x00\x01bruit'), det)
    a('det-vide', dict(RAPIDE, donnees=b''), det)
    a('det-position-tardive', dict(RAPIDE, donnees=FLUX_MSM, garde=1.0), det)
    a('det-ferme', None, [{'p': D, 'corps': {'kind': 'tcp', 'address': '127.0.0.1:1'}},
                          {'p': D, 'corps': {'kind': 'tcp', 'address': 'nulle-part'}},
                          {'p': D, 'corps': {'kind': 'tcp', 'address': 'hote.invalid:5015'}},
                          {'p': D, 'corps': {'kind': 'tcp', 'address': '127.0.0.1:99999'}},
                          {'p': D, 'corps': {'kind': 'tcp', 'address': '[::1]:1'}},
                          {'p': D, 'corps': {'kind': 'serial', 'device': '/dev/absent-scl'}},
                          {'p': D, 'corps': {'kind': 'serial', 'device': '/dev/absent-scl', 'baud': 9600}}])
    a('det-pty', dict(RAPIDE, donnees=FLUX_1005, garde=0.5), [{'p': D, 'corps': S}], pty=True)
    a('det-pty-sans-debit', dict(RAPIDE, donnees=FLUX_MSM, garde=0.5), [{'p': D, 'corps': {'kind': 'serial', 'device': '@T'}}],
      pty=True)
    a('det-pty-inconnu', dict(RAPIDE, donnees=b'xyz', garde=0.5), [{'p': D, 'corps': {'kind': 'serial', 'device': '@T'}}], pty=True)
    # Moyenne de position.
    sv = {'input': T, 'seconds': 5}
    a('moy-1005', dict(RAPIDE, donnees=FLUX_1005), [{'p': V, 'corps': sv}, attendre])
    a('moy-gga', dict(RAPIDE, donnees=FLUX_GGA), [{'p': V, 'corps': dict(sv, seconds=999999)}, attendre])
    a('moy-pvt', dict(RAPIDE, donnees=FLUX_PVT), [{'p': V, 'corps': sv}, attendre])
    a('moy-sbf', dict(RAPIDE, donnees=FLUX_SBF + FLUX_GGA), [{'p': V, 'corps': sv}, attendre])
    a('moy-rien', dict(RAPIDE, donnees=b'bruit'), [{'p': V, 'corps': sv}, attendre])
    a('moy-ferme', None, [{'p': V, 'corps': {'input': {'kind': 'tcp', 'address': '127.0.0.1:1'}, 'seconds': 0}},
                          attendre,
                          {'p': V, 'corps': {'input': {'kind': 'serial', 'device': '/dev/absent-scl'}, 'seconds': 40}},
                          attendre])
    a('moy-arret', dict(RAPIDE, donnees=FLUX_1005, garde=30), [
        {'p': V, 'corps': sv}, {'pause': 1.0}, {'m': 'GET', 'p': V}, {'m': 'DELETE', 'p': V}, {'m': 'GET', 'p': V},
        {'p': V, 'corps': sv}, {'pause': 1.0}, {'p': V, 'corps': sv}, {'pause': 1.0}, {'m': 'GET', 'p': V},
        {'p': W, 'corps': {'input': T, 'model': 'um980', 'port': 'usb'}}, {'m': 'GET', 'p': V},
        {'p': W, 'corps': {'input': T, 'model': 'x20p', 'port': 'usb'}}, {'m': 'GET', 'p': V}])
    a('moy-pty', dict(RAPIDE, donnees=FLUX_GGA, garde=0.5), [{'p': V, 'corps': {'input': {'kind': 'serial', 'device': '@T'},
                                                                   'seconds': 30}}, attendre], pty=True)
    # Configurer le récepteur : aperçu, envoi, retour arrière.
    U = {'input': T, 'model': 'x20p', 'port': 'usb'}
    a('rx-ublox', UBX_SORTIE, [
        {'p': W, 'corps': U},
        {'p': A, 'corps': dict(U, confirm=True)},
        {'p': R, 'corps': {'input': T, 'backup': '@B', 'confirm': True}},
        {'p': R, 'corps': {'input': T, 'backup': '@B', 'confirm': True}},
        {'p': W, 'corps': U},
        {'p': A, 'corps': dict(U, confirm=True)},
        {'p': W, 'corps': U},
        {'p': A, 'corps': dict(U, confirm=True)},
        {'pause': 1.1},
        {'p': A, 'corps': dict(U, confirm=True, persist=True)},
        {'p': R, 'corps': {'input': T, 'backup': '@B', 'confirm': True}},
        {'p': R, 'corps': {'input': T, 'backup': '@B', 'confirm': True, 'persist': True}},
        {'p': W, 'corps': dict(U, model='ublox_brut', port='uart2', rate_hz=10)}])
    a('rx-ublox-brut', {'kind': 'ublox', 'rawx': 2, 'sfrbx': 1},
      [{'p': A, 'corps': dict(U, model='f9p_brut', confirm=True)}])
    a('rx-ublox-manque', {'kind': 'ublox', 'sortie': [1077, 4094]}, [{'p': A, 'corps': dict(U, confirm=True)}])
    a('rx-ublox-refus', {'kind': 'ublox', 'refus': 1, 'values': {0x30210001: 250}}, [
        {'p': A, 'corps': dict(U, confirm=True)}, {'p': R, 'corps': {'input': T, 'backup': '@B', 'confirm': True}}])
    a('rx-ublox-muet', {'kind': 'ublox', 'valget_muet': True}, [{'p': W, 'corps': U},
                                                                {'p': A, 'corps': dict(U, confirm=True)}])
    a('rx-ublox-inconnues', {'kind': 'ublox', 'unknown': [0x40030003, 0x20030001]},
      [{'p': W, 'corps': U}, {'p': A, 'corps': dict(U, confirm=True)}])
    a('rx-ublox-ment', {'kind': 'ublox', 'ment': True},
      [{'p': A, 'corps': dict(U, confirm=True)}, {'p': R, 'corps': {'input': T, 'backup': '@B', 'confirm': True}}])
    a('rx-ublox-ferme', None, [{'p': W, 'corps': dict(U, input={'kind': 'tcp', 'address': '127.0.0.1:1'})},
                               {'p': A, 'corps': dict(U, input={'kind': 'tcp', 'address': '127.0.0.1:1'},
                                                      confirm=True)}])
    sauv = {'kind': 'ublox_config_backup', 'at_utc': '2026-01-01T00:00:00Z', 'device': '/dev/x',
            'values': [{'key': 0x40520001, 'name': 'CFG-UART1-BAUDRATE', 'value': 38400},
                       {'key': 0x30210001, 'name': 'CFG-RATE-MEAS', 'value': 1000}]}
    a('rx-restore-debit', {'kind': 'ublox', 'values': {0x30210001: 200}},
      [{'p': R, 'corps': {'input': T, 'backup': 'ubx-config-avant-1.json', 'confirm': True}},
       {'p': R, 'corps': {'input': T, 'backup': 'ubx-config-avant-1.json', 'confirm': True}},
       {'p': R, 'corps': {'input': T, 'backup': 'ubx-config-avant-2.json', 'confirm': True}},
       {'p': R, 'corps': {'input': T, 'backup': 'ubx-config-avant-3.json', 'confirm': True}},
       {'p': R, 'corps': {'input': T, 'backup': 'ubx-config-avant-4.json', 'confirm': True}},
       {'p': R, 'corps': {'input': T, 'backup': 'ubx-config-avant-5.json', 'confirm': True}}],
      prep=plusieurs(ecrire('etc/ubx-config-avant-1.json', json.dumps(sauv)),
                     ecrire('etc/ubx-config-avant-2.json', json.dumps(dict(sauv, values=sauv['values'][:1]))),
                     ecrire('etc/ubx-config-avant-3.json', json.dumps(dict(sauv, kind='autre'))),
                     ecrire('etc/ubx-config-avant-4.json', json.dumps(dict(sauv, values=[]))),
                     ecrire('etc/ubx-config-avant-5.json/x', 'dossier')))
    a('rx-unicore', {'kind': 'unicore', 'sortie': [1005, 1074, 1077, 1084, 1087, 1094, 1097, 1124, 1127]},
      [{'p': W, 'corps': dict(U, model='um980')}, {'p': A, 'corps': dict(U, model='um980', confirm=True, rate_hz=2)}])
    a('rx-unicore-refus', {'kind': 'unicore', 'refus': 2}, [{'p': A, 'corps': dict(U, model='um980', confirm=True)}])
    se = {'kind': 'septentrio', 'sortie': [1005, 1077, 1087, 1097, 1127, 1230]}
    M = dict(U, model='mosaic', confirm=True)
    a('rx-septentrio', se, [{'p': A, 'corps': M}])
    a('rx-septentrio-login', se, [{'p': A, 'corps': dict(M, login={'user': 'base', 'password': 'motdepasse-1',
                                                                  'save': True})}])
    a('rx-septentrio-login-garde', se, [{'p': A, 'corps': M}], prep=ecrire('etc/secrets/septentrio-login', LOGIN, 0o600))
    a('rx-septentrio-refus', dict(se, login_refus=True),
      [{'p': A, 'corps': dict(M, login={'user': 'base', 'password': 'faux', 'save': True})}])
    a('rx-septentrio-not-authorized', dict(se, refus=0, refus_texte=b'Not Authorized (login first)'),
      [{'p': A, 'corps': M}])
    # Port série (pseudo-terminal) : débit changé, port tenu par un autre programme.
    P = {'input': S, 'model': 'x20p', 'port': 'uart1'}
    a('rx-pty', dict(UBX_SORTIE, plusieurs=True), [{'p': W, 'corps': P}, {'p': A, 'corps': dict(P, confirm=True)}],
      pty=True)
    a('rx-pty-debit', dict(UBX_SORTIE, plusieurs=True),
      [{'p': W, 'corps': dict(P, uart_baud=460800)}, {'p': A, 'corps': dict(P, uart_baud=460800, confirm=True)}],
      pty=True)
    a('rx-pty-debit-meme', UBX_SORTIE, [{'p': W, 'corps': dict(P, uart_baud=115200)}], pty=True)
    a('rx-pty-debit-refus', dict(UBX_SORTIE, refus=7, plusieurs=True),
      [{'p': A, 'corps': dict(P, uart_baud=230400, confirm=True)}],
      pty=True)
    a('rx-pty-occupe', {'kind': 'ublox', 'garde': True}, [{'p': W, 'corps': P}, {'p': A, 'corps': dict(P, confirm=True)},
                                                          {'p': R, 'corps': {'input': S, 'backup': '@B',
                                                                             'confirm': True}}], pty=True)
    # Station en service : maintenance ouverte (jeton), port de la chaîne seulement.
    a('srv-detect', dict(RAPIDE, donnees=FLUX_1005), [
        {'p': D, 'corps': T}, {'p': D, 'corps': {'kind': 'tcp', 'address': '127.0.0.1:1'}},
        {'p': D, 'corps': {'kind': 'serial', 'device': '/dev/x'}}, {'p': D, 'corps': T, 'code': 'FAUX'},
        {'p': D, 'corps': b'{', 'h': {'Content-Type': 'application/json'}},
        {'p': V, 'corps': {'input': {'kind': 'tcp', 'address': ' 127.0.0.1:@P '}, 'seconds': 1}}, attendre,
        {'p': V, 'corps': sv}, {'pause': 1.0}, {'m': 'DELETE', 'p': V}, {'m': 'GET', 'p': V}], service=True)
    a('srv-rx', UBX_SORTIE, [{'p': W, 'corps': U}, {'p': A, 'corps': dict(U, confirm=True)},
                             {'p': R, 'corps': {'input': T, 'backup': '@B', 'confirm': True}},
                             {'p': V, 'corps': dict(sv, seconds=60)}], service=True)
    # Une opération à la fois sur le récepteur (409), maintenance non fermée pendant une opération.
    occupe = [{'p': W, 'corps': U}, {'p': A, 'corps': dict(U, confirm=True)},
              {'p': R, 'corps': {'input': T, 'backup': 'ubx-config-avant-x.json', 'confirm': True}},
              {'p': W, 'corps': dict(U, model='um980')}, {'p': W, 'corps': dict(U, model='zed')},
              {'p': A, 'corps': dict(U)}, {'m': 'GET', 'p': V}]
    a('rx-occupe', {'kind': 'ublox', 'valget_muet': True}, [{'ensemble': occupe}, {'p': W, 'corps': dict(U, model='um980')}])
    a('srv-occupe', {'kind': 'ublox', 'valget_muet': True},
      [{'ensemble': occupe + [{'fermer': True}]}, {'p': W, 'corps': dict(U, model='um980')}], service=True)


# ---- Doublure u-blox (--simulate-ublox) --------------------------------------------------------------
def doublure(nom, conversation, adresse=None, occupe=False):
    if SEULS and nom not in SEULS:
        return
    res = {}
    for qui in 'RC':
        d = f'{RACINE}/{qui}/{nom}'
        os.makedirs(d)
        g = None
        if occupe:
            g = socket.socket()
            g.bind(('127.0.0.1', 0))
            g.listen(1)
            port = g.getsockname()[1]
        else:
            t = socket.socket()
            t.bind(('127.0.0.1', 0))
            port = t.getsockname()[1]
            t.close()
        a = adresse or f'127.0.0.1:{port}'
        e = {k: v for k, v in os.environ.items() if not k.startswith(('RUST_', 'STATION_', 'SCL_'))}
        e['HOME'] = d
        p = subprocess.Popen(binaire(qui) + ['--simulate-ublox', a], cwd=d, env=e, stdin=subprocess.DEVNULL,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        recu = []
        if conversation:
            c = None
            for _ in range(400):
                try:
                    c = socket.create_connection(('127.0.0.1', port), timeout=5)
                    break
                except OSError:
                    time.sleep(0.05)
            for envoi, attente in conversation:
                if envoi in ('ferme', 'rst'):
                    if envoi == 'rst':
                        c.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, b'\x01\x00\x00\x00\x00\x00\x00\x00')
                    c.close()
                    time.sleep(0.3)
                    c = socket.create_connection(('127.0.0.1', port), timeout=5)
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
        try:
            p.wait(timeout=1.5 if conversation else 30)
        except subprocess.TimeoutExpired:
            p.terminate()
            p.wait(timeout=30)
        if g:
            g.close()
        out, err = p.stdout.read().decode(errors='replace'), p.stderr.read().decode(errors='replace')
        res[qui] = (p.returncode, masquer_rx(masquer(out)), masquer_rx(masquer(err)), recu, arbre(d))
    cmp_n = servi(nom, res)
    for i, what in enumerate(('code', 'sortie', 'erreurs', 'réponses', 'fichiers')):
        cmp_n(f'{nom} [{what}]', res['R'][i], res['C'][i])


def doublures():
    cles = [0x30210001, 0x209102BF, 0x209102CE, 0x209102A6, 0x20910233, 0x20910008, 0x40030003, 0x10740001]
    valget = ubx(6, 0x8b, bytes(4) + b''.join(k.to_bytes(4, 'little') for k in cles))
    items = b''.join(k.to_bytes(4, 'little') + (1).to_bytes(8, 'little')[:ksize(k)] for k in cles)
    valset = ubx(6, 0x8a, bytes([0, 1, 0, 0]) + items)
    doublure('sim-conversation', [
        (valget, 0.4),
        (b'\x00\xb5' + valset, 0.4),
        (valget, 1.5),
        (ubx(6, 0x8a, bytes([0, 1, 0, 0]) + b'\x01\x00\x00\x70\x05'), 0.4),
        (ubx(6, 0x8b, bytes(4) + b'\x01\x00'), 0.4),
        (b'\xb5\x62\x06\x8b\x04\x00\x00\x00\x00\x00\x00\x00', 0.4),
        ('ferme', 0),
        (valget[:5], 0.2),
        (valget[5:], 0.4),
        ('rst', 0),
        (valget, 0.4),
    ])
    doublure('sim-panique-valget', [(valget, 0.3), (ubx(6, 0x8b, b'\x00'), 0.5)])
    doublure('sim-panique-valset', [(ubx(6, 0x8a, b''), 0.5)])
    doublure('sim-adresse', None, adresse='nulle-part')
    doublure('sim-port-faux', None, adresse='127.0.0.1:x')
    doublure('sim-occupe', None, occupe=True)


# ---- --reset-password ---------------------------------------------------------------------------------
SYSTEMCTL = '#!/bin/sh\necho "faux systemctl : $*" >> "$(dirname "$0")/../systemctl.txt"\necho "systemctl : $*"\nexit %d\n'


def place_mdp(nom, r, c, cmp):
    """Écart voulu : le mot de passe de la page se change dans Système › Machine (Rust : Réglages › Station)."""
    vieux, neuf = 'puis changez-le dans Réglages › Station)', 'puis changez-le dans Système › Machine)'
    if vieux not in r:
        return r, c
    cmp(f'{nom} [où changer le mot de passe]', (1, 0, 0, 1), (r.count(vieux), r.count(neuf), c.count(vieux), c.count(neuf)))
    return r.replace(vieux, neuf), c


def acces_local(nom, r, c, cmp):
    """Écart voulu : le premier mot de passe choisi écrit que l'accès local reste libre (acces-local.json)."""
    cmp(f'{nom} [accès local gardé]', [('acces-local.json', 'f', '0o600', '{"required":false}\n')],
        [x for x in c if x[0] == 'acces-local.json'])
    return r, [x for x in c if x[0] != 'acces-local.json']


def mot_de_passe(nom, prep, saisies=None, systemctl=0, config='s.toml'):
    """saisies : lignes tapées sur un pseudo-terminal après chaque invite (None : entrée standard
    vide, pas de terminal). Le faux systemctl est seul dans PATH (jamais le vrai)."""
    if SEULS and nom not in SEULS:
        return
    import select
    res = {}
    for qui in 'RC':
        d = f'{RACINE}/{qui}/{nom}'
        os.makedirs(f'{d}/bin')
        if prep:
            prep(d)
        if systemctl is not None:
            with open(f'{d}/bin/systemctl', 'w') as h:
                h.write(SYSTEMCTL % systemctl)
            os.chmod(f'{d}/bin/systemctl', 0o755)
        e = {k: v for k, v in os.environ.items() if not k.startswith(('RUST_', 'STATION_', 'SCL_'))}
        e.update({'HOME': d, 'PATH': f'{d}/bin'})
        args = binaire(qui) + ['--reset-password', '-c', config.replace('@D', d)]
        ecran = b''
        if saisies is None:
            p = subprocess.run(args, cwd=d, env=e, input=b'', capture_output=True, timeout=300)
            rc, out, err = p.returncode, p.stdout, p.stderr
        else:
            m, sl = os.openpty()
            p = subprocess.Popen(args, cwd=d, env=e, stdin=sl, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            os.close(sl)
            err = b''
            for k, ligne in enumerate(saisies):
                fin = time.time() + 120
                while err.count(b' : ') <= k and time.time() < fin and p.poll() is None:
                    r, _, _ = select.select([p.stderr], [], [], 0.2)
                    if r:
                        x = os.read(p.stderr.fileno(), 4096)
                        if not x:
                            break
                        err += x
                time.sleep(0.3)
                os.write(m, ligne)
            out, e2 = p.communicate(timeout=300)
            err += e2
            rc = p.returncode
            while True:
                r, _, _ = select.select([m], [], [], 0.1)
                if not r:
                    break
                try:
                    x = os.read(m, 4096)
                except OSError:
                    break
                if not x:
                    break
                ecran += x
            os.close(m)
        logs, o, er = journaux(out.decode(errors='replace'), err.decode(errors='replace'))
        # Écart voulu n° 3 : la cause d'une erreur TOML n'est pas reproduite.
        er = re.sub(r'(station.toml invalide)\n\nCaused by:\n    TOML parse error.*', r'\1', er, flags=re.S).rstrip('\n') + '\n'
        o = re.sub(r'station : [A-Za-z0-9x]{20}\n', 'station : <tiré>\n', o)
        fichiers = []
        for x in arbre(d):
            x = list(x)
            if x[0].endswith('pw') or x[0].endswith('ui-password'):
                if len(x) > 3:
                    x[3] = re.sub(r'^pbkdf2-sha256\$100000\$[A-Za-z0-9+/]{22}==\$[A-Za-z0-9+/]{43}=\n$', '<empreinte>',
                                  x[3])
            if x[0].endswith('.jsonl') and len(x) > 3:
                x[3] = re.sub(r'securite-\d+', 'securite-<ms>', x[3])
                x[3] = re.sub(r'"at_utc":"[^"]*"', '"at_utc":"…"', x[3])
            fichiers.append(tuple(x))
        res[qui] = (rc, masquer(o), masquer(er), logs, ecran, fichiers)
    cmp_n = servi(nom, res)
    for i, what in enumerate(('code', 'sortie', 'erreurs', 'journal', 'écran', 'fichiers')):
        if what == 'sortie' and nom in ('pw-tire-systemctl-1', 'pw-sans-systemctl'):
            JUGE.ecart('relance dans un conteneur',
                       lambda r, c, cmp: place_mdp(nom, *relance_conteneur(r, c, cmp), cmp), f'{nom} [{what}]',
                       res['R'][i], res['C'][i], comparer)
            continue
        if what == 'sortie':
            JUGE.ecart('place du mot de passe', lambda r, c, cmp: place_mdp(nom, r, c, cmp), f'{nom} [{what}]', res['R'][i],
                       res['C'][i], comparer)
            continue
        if what == 'fichiers' and nom in ('pw-etats', 'pw-fichier', 'pw-absolu'):
            JUGE.ecart('premier mot de passe', lambda r, c, cmp: acces_local(nom, r, c, cmp), f'{nom} [{what}]',
                       res['R'][i], res['C'][i], comparer)
            continue
        cmp_n(f'{nom} [{what}]', res['R'][i], res['C'][i])


def mots_de_passe():
    m = mot_de_passe
    base = plusieurs(ecrire('s.toml', CONFIG), ecrire('secrets/sessions.json', '{}', 0o600),
                     ecrire('secrets/ui-password', 'ancien\n', 0o600))
    m('pw-tire', base)
    m('pw-tire-systemctl-1', base, systemctl=1)
    m('pw-sans-systemctl', base, systemctl=None)
    m('pw-sans-config', None)
    m('pw-config-invalide', ecrire('s.toml', 'x = = 1'))
    m('pw-etats', plusieurs(ecrire('s.toml', CONFIG), ecrire('etats.jsonl', '{"id":"x"}\n')))
    m('pw-fichier', ecrire('s.toml', CONFIG + '[api]\npassword_file = "etc/pw"\n'))
    m('pw-absolu', lambda d: ecrire('s.toml', CONFIG + f'[api]\npassword_file = "{d}/abs/pw"\n')(d), config='@D/s.toml')
    m('pw-secrets-fichier', plusieurs(ecrire('s.toml', CONFIG), ecrire('secrets', 'x')))
    m('pw-tty', base, saisies=[b'nouveau secret 1\n', b'nouveau secret 1\n'])
    m('pw-tty-differe', base, saisies=[b'nouveau secret 1\n', b'nouveau secret 2\n'])
    m('pw-tty-court', base, saisies=[b'court\n', b'court\n'])
    m('pw-tty-vide', base, saisies=[b'\n'])
    m('pw-tty-utf8', base, saisies=[b'\xff\xfe mot\n'])
    m('pw-tty-cr', base, saisies=[b'mot de passe long\r', b'mot de passe long\n'])


def main():
    essai_nom_servi()
    essai_page_assistant()
    essai_acces()
    if os.path.exists(RACINE):
        shutil.rmtree(RACINE)
    os.makedirs(RACINE)
    commandes()
    assistants()
    inscriptions()
    recepteurs()
    recepteurs_assistant()
    doublures()
    mots_de_passe()
    COMPTE['ecarts'] += JUGE.fin(COMPTE['ecarts'])
    print(f"banc exécutable : {COMPTE['comparaisons']} comparaisons, {COMPTE['ecarts']} écarts")
    shutil.rmtree(RACINE, ignore_errors=True)
    sys.exit(1 if COMPTE['ecarts'] else 0)


JUGE = charger_gel().juge('cli', globals())
main()

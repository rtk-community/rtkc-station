# SPDX-License-Identifier: AGPL-3.0-or-later
"""Fichier C de l'interface de la Station C, sans la Station Rust (sortie du Rust, étape 1 :
c_port/docs/station-sortie-du-rust.md).

gen_ui.py (inchangé) lit ses fichiers sous une racine de dépôt : `crates/station-core/src/ui` (ancienne
interface), `crates/charte`, et `Cargo.lock` pour `bibliotheques.json`. Ce programme lui donne une
racine d'emprunt : un dossier de liens vers chaque entrée de la vraie racine, sauf
`crates/station-core/src/ui`, qui pointe vers l'interface où qu'elle soit (`--ui` : aujourd'hui
dans crates/station-core, à l'étape 3 dans c_port/station-reseau/ui-ancienne), et sauf `Cargo.lock`,
absent. Puis il remplace `bibliotheques.json` (vide sans Cargo.lock) par la liste des bibliothèques C
réellement liées, tirée de la ligne de liens (`--libs`) et de bibliotheques-c.tsv.

  python3 -I ui_construire.py --racine <dépôt> --ui <dossier de l'interface> --libs "<options -l…>"
                              --cc "<compilateur>" <sortie.c>
  python3 -I ui_construire.py --json --libs "…" --cc "…"          liste seule, sur la sortie standard
  python3 -I ui_construire.py --verifier <exécutable> --libs "…" --cc "…"
        compare la liste aux bibliothèques que l'exécutable charge (readelf -d) ; code 1 si écart

La version de chaque bibliothèque est lue dans son fichier pkg-config, sous la racine système du
compilateur (`--sysroot=` de --cc, paquet statique) ou par pkg-config de la machine ; celle de musl
dans la base apk de la racine ; celle de la glibc par getconf. Rien n'est lu dans Cargo."""
import glob
import json
import os
import re
import shlex
import subprocess
import sys
import tempfile

ICI = os.path.dirname(os.path.abspath(__file__))
TSV = os.path.join(ICI, 'bibliotheques-c.tsv')


class Erreur(Exception):
    pass


def lire_tsv(chemin=TSV):
    lignes = {}
    with open(chemin, encoding='utf-8') as f:
        for n, l in enumerate(f, 1):
            l = l.rstrip('\n')
            if not l or l.startswith('#'):
                continue
            c = l.split('\t')
            if len(c) != 5 or not all(c):
                raise Erreur(f'{chemin}:{n} : cinq colonnes non vides attendues')
            if c[0] in lignes:
                raise Erreur(f'{chemin}:{n} : {c[0]} en double')
            lignes[c[0]] = {'nom': c[1], 'module': c[2], 'licence': c[3], 'source': c[4]}
    return lignes


def sysroot(cc):
    for m in shlex.split(cc):
        if m.startswith('--sysroot='):
            return m[len('--sysroot='):]
    return None


def libc_de(cc):
    """musl ou glibc, d'après la cible du compilateur."""
    try:
        cible = subprocess.run(shlex.split(cc) + ['-dumpmachine'], capture_output=True, text=True,
                               check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError) as e:
        raise Erreur(f'compilateur illisible ({cc}) : {e}')
    return 'musl' if 'musl' in cible else 'glibc'


def version_pc(module, racine):
    if racine:
        motifs = ['usr/lib/pkgconfig', 'usr/share/pkgconfig', 'usr/lib/*/pkgconfig', 'usr/local/lib/pkgconfig']
        for m in motifs:
            for d in sorted(glob.glob(os.path.join(racine, m))):
                p = os.path.join(d, module + '.pc')
                if os.path.isfile(p):
                    with open(p, encoding='utf-8', errors='replace') as f:
                        for l in f:
                            if l.startswith('Version:'):
                                return l.split(':', 1)[1].strip()
        return ''
    try:
        return subprocess.run(['pkg-config', '--modversion', module], capture_output=True, text=True,
                              check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return ''


def version_apk(paquet, racine):
    if not racine:
        return ''
    try:
        with open(os.path.join(racine, 'lib/apk/db/installed'), encoding='utf-8', errors='replace') as f:
            bloc = f.read().split('\n\n')
    except OSError:
        return ''
    for b in bloc:
        champs = dict(l.split(':', 1) for l in b.splitlines() if len(l) > 2 and l[1] == ':')
        if champs.get('P') == paquet:
            return champs.get('V', '')
    return ''


def version_glibc(racine):
    if racine:
        return ''
    try:
        v = subprocess.run(['getconf', 'GNU_LIBC_VERSION'], capture_output=True, text=True, check=True).stdout
    except (OSError, subprocess.CalledProcessError):
        return ''
    return v.split()[-1] if v.split() else ''


def liste(libs, cc, tsv=None):
    """[[nom, version, licence], …] des bibliothèques liées, une fois chacune, triée par nom."""
    t = tsv or lire_tsv()
    racine = sysroot(cc)
    vus = {}
    options = [o for o in shlex.split(libs) if o.startswith('-l')]
    if not options:
        raise Erreur('aucune option -l dans --libs')
    for o in options + ['libc:' + libc_de(cc)]:
        e = t.get(o)
        if e is None:
            raise Erreur(f'{o} : bibliothèque liée absente de {TSV} (licence inconnue : refusée)')
        if e['nom'] == 'libc':
            continue
        if e['nom'] in vus:
            continue
        m = e['module']
        if m.startswith('apk:'):
            v = version_apk(m[4:], racine)
        elif m == '-':
            v = version_glibc(racine) if o == 'libc:glibc' else ''
        else:
            v = version_pc(m, racine)
        vus[e['nom']] = [e['nom'], v, e['licence']]
    return sorted(vus.values())


def racine_emprunt(racine, ui, dossier):
    """Racine de liens pour gen_ui.py : tout comme `racine`, sauf l'interface et Cargo.lock."""
    racine = os.path.abspath(racine)
    for e in os.listdir(racine):
        if e in ('Cargo.lock', 'crates', '.git'):
            continue
        os.symlink(os.path.join(racine, e), os.path.join(dossier, e))
    crates = os.path.join(dossier, 'crates')
    os.mkdir(crates)
    if os.path.isdir(os.path.join(racine, 'crates')):
        for e in os.listdir(os.path.join(racine, 'crates')):
            if e != 'station-core':
                os.symlink(os.path.join(racine, 'crates', e), os.path.join(crates, e))
    os.makedirs(os.path.join(crates, 'station-core/src'))
    os.symlink(os.path.abspath(ui), os.path.join(crates, 'station-core/src/ui'))


def octets_c(nom, b):
    lignes = [f'static const unsigned char {nom}[{len(b) + 1}] = {{']
    for k in range(0, len(b), 24):
        lignes.append('    ' + ','.join(str(x) for x in b[k:k + 24]) + ',')
    lignes.append('    0};')
    return '\n'.join(lignes)


def remplacer(texte, corps):
    """Fait pointer l'entrée bibliotheques.json de ST_UI_FILES vers `corps`."""
    motif = re.compile(r'^    \{"bibliotheques\.json", (F[0-9]+), [0-9]+\},$', re.M)
    m = motif.findall(texte)
    if len(m) != 1:
        raise Erreur(f'entrée bibliotheques.json introuvable ou en double dans la sortie de gen_ui.py ({len(m)})')
    texte = motif.sub(f'    {{"bibliotheques.json", F_BIBLIOTHEQUES_C, {len(corps)}}},', texte)
    i = texte.find('const st_ui_file ST_UI_FILES[]')
    if i < 0:
        raise Erreur('tableau ST_UI_FILES introuvable dans la sortie de gen_ui.py')
    # L'ancien tableau (liste vide tirée de Cargo.lock absent) n'est plus nommé : retiré, sinon
    # -Wunused-const-variable.
    ancien = re.compile(r'^static const unsigned char %s\[[0-9]+\] = \{\n(?:    .*\n)*?    0\};\n' % m[0], re.M)
    texte, n = ancien.subn('', texte)
    if n != 1:
        raise Erreur('tableau de bibliotheques.json introuvable dans la sortie de gen_ui.py')
    i = texte.find('const st_ui_file ST_UI_FILES[]')
    return texte[:i] + octets_c('F_BIBLIOTHEQUES_C', corps) + '\n\n' + texte[i:]


def charges(binaire):
    """Bibliothèques partagées que charge l'exécutable (NEEDED), sans le préfixe lib ni la version."""
    try:
        r = subprocess.run(['readelf', '-d', binaire], capture_output=True, text=True, check=True).stdout
    except (OSError, subprocess.CalledProcessError) as e:
        raise Erreur(f'readelf {binaire} : {e}')
    noms = re.findall(r'\(NEEDED\)\s+Shared library: \[([^\]]+)\]', r)
    return sorted({re.sub(r'\.so(\..*)?$', '', n) for n in noms}), 'statically linked' in subprocess.run(
        ['file', binaire], capture_output=True, text=True).stdout or not noms


def verifier(binaire, libs, cc):
    t = lire_tsv()
    attendu = {e[0] for e in liste(libs, cc, t)}
    noms, statique = charges(binaire)
    if statique:
        print(f'bibliotheques : {binaire} statique, rien à relire avec readelf ; liste {sorted(attendu)}')
        return 0
    # Chaque bibliothèque chargée doit être dans la liste (par son option -l), et réciproquement.
    par_l = {o[2:]: e['nom'] for o, e in t.items() if o.startswith('-l')}
    libc = {'libc', 'libm', 'libpthread', 'libdl', 'librt', 'ld-linux-x86-64', 'ld-linux-aarch64', 'ld-linux-armhf'}
    # Exécutions des sanitiseurs (make asan-station-c) : jamais liées au programme livré.
    outils = {'libasan', 'libubsan', 'libgcc_s', 'libstdc++', 'libclang_rt.asan', 'libclang_rt.ubsan_standalone'}
    vus, ecarts = set(), []
    for n in noms:
        if n in outils or n.startswith('libclang_rt.'):
            continue
        if n in libc:
            vus.add('GNU C Library' if libc_de(cc) == 'glibc' else 'musl')
            continue
        court = n[3:] if n.startswith('lib') else n
        # libevent_core-2.1 -> event_core ; libssl -> ssl
        court = re.sub(r'-[0-9.]+$', '', court)
        if court not in par_l:
            ecarts.append(f'{n} chargée mais absente de bibliotheques-c.tsv')
        else:
            vus.add(par_l[court])
    for a in sorted(attendu - vus):
        ecarts.append(f'{a} annoncée mais pas chargée par {binaire}')
    for e in ecarts:
        print('ÉCART bibliotheques : ' + e)
    print(f'bibliotheques : {len(noms)} bibliothèques chargées, {len(attendu)} annoncées, {len(ecarts)} écarts')
    return 1 if ecarts else 0


def main(argv):
    a = {'--racine': None, '--ui': None, '--libs': None, '--cc': None, '--verifier': None}
    json_seul, sortie, k = False, None, 0
    while k < len(argv):
        x = argv[k]
        if x == '--json':
            json_seul = True
        elif x in a:
            k += 1
            if k >= len(argv):
                raise Erreur(f'{x} sans valeur')
            a[x] = argv[k]
        elif sortie is None and not x.startswith('--'):
            sortie = x
        else:
            raise Erreur(f'argument inconnu : {x}')
        k += 1
    if a['--libs'] is None or a['--cc'] is None:
        raise Erreur('--libs et --cc sont obligatoires')
    if a['--verifier']:
        return verifier(a['--verifier'], a['--libs'], a['--cc'])
    corps = json.dumps(liste(a['--libs'], a['--cc']), ensure_ascii=False, separators=(',', ':')).encode('utf-8')
    if json_seul:
        sys.stdout.write(corps.decode('utf-8') + '\n')
        return 0
    if not (a['--racine'] and a['--ui'] and sortie):
        raise Erreur('--racine, --ui et la sortie sont obligatoires')
    if not os.path.isfile(os.path.join(a['--ui'], 'station.html')):
        raise Erreur(f"interface introuvable : {a['--ui']}/station.html")
    with tempfile.TemporaryDirectory(prefix='ui-station-') as d:
        racine_emprunt(a['--racine'], a['--ui'], d)
        brut = os.path.join(d, 'st_ui_data.c')
        r = subprocess.run([sys.executable, '-I', os.path.join(ICI, 'gen_ui.py'), d, brut],
                           env=dict(os.environ, CARGO_HOME=os.path.join(d, 'pas-de-cargo')))
        if r.returncode != 0:
            raise Erreur(f'gen_ui.py : code {r.returncode}')
        with open(brut, encoding='utf-8') as f:
            texte = remplacer(f.read(), corps)
    tmp = sortie + '.tmp'
    with open(tmp, 'w', encoding='utf-8') as f:
        f.write(texte)
    os.replace(tmp, sortie)
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main(sys.argv[1:]))
    except Erreur as e:
        print(f'ui_construire : {e}', file=sys.stderr)
        sys.exit(1)

"""Interface web servie par la Station (lot A, tranche 2) : écrit un fichier C qui contient, octet
pour octet, les pages et scripts que station-core inclut par `include_str!` (src/ui, charte
commune, police des titres de la charte), la page Master dérivée comme `UI_MASTER`, et `bibliotheques.json` calculé comme
crates/station-core/build.rs (graphe des dépendances de Cargo.lock, licences lues dans le dépôt
local de Cargo). Usage : python3 -I gen_ui.py <racine du dépôt> <sortie.c>

Programme unique (une seule Station) : settings.js et i18n-en.js passent par ui_unique.unifier
(réglages pro selon le mode, « mode pro » au lieu de « Master ») ; la page Master n'est plus servie
quand le programme unique tourne (même page pour tous), elle reste pour les essais d'édition."""
import importlib.util
import os
import sys

_spec = importlib.util.spec_from_file_location('ui_unique', os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                                          'ui_unique.py'))
ui_unique = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ui_unique)

RACINE = sys.argv[1]
SORTIE = sys.argv[2]
UI = os.path.join(RACINE, 'crates/station-core/src/ui')

FICHIERS = [
    ('common.js', 'common.js'), ('i18n-en.js', 'i18n-en.js'), ('settings.js', 'settings.js'),
    ('hubx.js', 'hubx.js'), ('monitor.js', 'monitor.js'), ('agents.js', 'agents.js'),
    ('tabs.js', 'tabs.js'), ('receiver.js', 'receiver.js'), ('system.js', 'system.js'),
    ('diag.js', 'diag.js'), ('records.js', 'records.js'), ('flux.js', 'flux.js'),
    ('webui.js', 'webui.js'), ('position.js', 'position.js'),
]

POLICES = ['BricolageGrotesque-variable.ttf', 'OFL-BricolageGrotesque.txt']


def lire(p):
    with open(p, 'rb') as f:
        return f.read()


# ---- build.rs ------------------------------------------------------------------------------
def valeur(ligne, cle):
    if not ligne.startswith(cle):
        return None
    reste = ligne[len(cle):].lstrip()
    if not reste.startswith('='):
        return None
    return reste[1:].strip().strip('"')


def lire_lock(texte):
    paquets = []
    courant = None
    dans_deps = False
    for ligne in texte.splitlines():
        l = ligne.strip()
        if l == '[[package]]':
            if courant is not None:
                paquets.append(courant)
            courant = {'nom': '', 'version': '', 'source': None, 'deps': []}
            dans_deps = False
            continue
        if courant is None:
            continue
        if dans_deps:
            if l.startswith(']'):
                dans_deps = False
            else:
                d = l.rstrip(',')
                if d.startswith('"'):
                    courant['deps'].append(d[1:].rstrip('"'))
            continue
        for cle in ('name', 'version', 'source'):
            v = valeur(l, cle)
            if v is not None:
                courant[{'name': 'nom', 'version': 'version', 'source': 'source'}[cle]] = v
                break
        else:
            if l.startswith('dependencies = ['):
                dans_deps = not l.endswith(']')
    if courant is not None:
        paquets.append(courant)
    return paquets


def autre_systeme(nom):
    return any(nom.startswith(p) for p in
               ('windows', 'winapi', 'wasm', 'web-sys', 'js-sys', 'wasi', 'redox', 'hermit'))


def licence(depot, nom, version):
    if depot is None or not os.path.isdir(depot):
        return ''
    for e in os.listdir(depot):
        toml = os.path.join(depot, e, f'{nom}-{version}', 'Cargo.toml')
        try:
            t = lire(toml).decode('utf-8')
        except (OSError, UnicodeDecodeError):
            continue
        for l in t.splitlines():
            v = valeur(l.strip(), 'license')
            if v is not None:
                return v
        return ''
    return ''


def json_str(s):
    o = '"'
    for c in s:
        if c == '"':
            o += '\\"'
        elif c == '\\':
            o += '\\\\'
        elif ord(c) < 0x20:
            o += ' '
        else:
            o += c
    return o + '"'


def bibliotheques():
    try:
        texte = lire(os.path.join(RACINE, 'Cargo.lock')).decode('utf-8')
        paquets = lire_lock(texte)
    except OSError:
        paquets = []
    par_nom = {}
    for i, p in enumerate(paquets):
        par_nom.setdefault(p['nom'], []).append(i)

    def trouver(dep):
        it = dep.split()
        if not it:
            return None
        cands = par_nom.get(it[0])
        if not cands:
            return None
        if len(it) > 1:
            for i in cands:
                if paquets[i]['version'] == it[1]:
                    return i
            return None
        return cands[0]

    racine = trouver('rtkc-station')
    if racine is None:
        racine = trouver('station-core')
    vus = set()
    pile = [] if racine is None else [racine]
    while pile:
        i = pile.pop()
        if i in vus:
            continue
        vus.add(i)
        for d in paquets[i]['deps']:
            j = trouver(d)
            if j is not None and not autre_systeme(paquets[j]['nom']):
                pile.append(j)
    home = os.environ.get('CARGO_HOME') or (os.path.join(os.environ['HOME'], '.cargo') if 'HOME' in os.environ else None)
    depot = os.path.join(home, 'registry/src') if home else None
    lignes = sorted((paquets[i]['nom'], paquets[i]['version'], licence(depot, paquets[i]['nom'], paquets[i]['version']))
                    for i in vus if paquets[i]['source'] is not None)
    corps = ','.join(f'[{json_str(n)},{json_str(v)},{json_str(l)}]' for n, v, l in lignes)
    return f'[{corps}]'.encode('utf-8')


def replacen(s, a, b):
    i = s.find(a)
    return s if i < 0 else s[:i] + b + s[i + len(a):]


def tableau(nom, b):
    lignes = [f'static const unsigned char {nom}[{len(b) + 1}] = {{']
    for k in range(0, len(b), 24):
        lignes.append('    ' + ','.join(str(x) for x in b[k:k + 24]) + ',')
    lignes.append('    0};')
    return '\n'.join(lignes)


def main():
    station = lire(os.path.join(UI, 'station.html'))
    s = station.decode('utf-8')
    master = replacen(s, '<title>Station de RTK Community</title>', '<title>Station de RTK Community Master</title>')
    master = replacen(master, '>Station de RTK Community<small', '>Station de RTK Community Master<small').encode('utf-8')
    corps = [('station.html', station), ('station-master.html', master),
             ('setup.html', lire(os.path.join(UI, 'setup.html')))]
    corps += [(n, ui_unique.unifier(n, lire(os.path.join(UI, f)))) for n, f in FICHIERS]
    corps.append(('bibliotheques.json', bibliotheques()))
    corps.append(('charte.css', lire(os.path.join(RACINE, 'crates/charte/charte.css'))))
    # Police des titres de la charte et sa licence (Station C seulement : servies à /polices/).
    for n in POLICES:
        corps.append(('polices/' + n, lire(os.path.join(RACINE, 'crates/charte/polices', n))))
    out = ['/* Engendré par station-reseau/gen_ui.py : ne pas modifier. */',
           '#include "station/st_ui.h"', '']
    for k, (n, b) in enumerate(corps):
        out.append(tableau(f'F{k}', b))
    out.append('')
    out.append('const st_ui_file ST_UI_FILES[] = {')
    for k, (n, b) in enumerate(corps):
        out.append(f'    {{"{n}", F{k}, {len(b)}}},')
    out.append('    {nullptr, nullptr, 0},')
    out.append('};')
    tmp = SORTIE + '.tmp'
    with open(tmp, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out) + '\n')
    os.replace(tmp, SORTIE)


main()

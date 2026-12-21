#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Gel des oracles de parité de la Station (sortie du Rust, étapes 5 à 8), avec le Rust.

    python3 -I station/geler_oracles.py <BUILD> <oracles Rust> <dossier du gel>

Pour chaque oracle figé : deux passages de l'oracle Rust (le second, pour les oracles sans horloge,
sous libfaketime avec 25 heures d'avance), sommes comparées fonction par fonction ; le gel échoue au
moindre écart des sorties. Écrit <oracle>.sommes.tsv et <oracle>.blocs.tsv (tools/gel_sommes.py),
station-rinex.instants (instants relevés dans le corpus figé) et LISEZ-MOI.md (commande, commit,
date, rustc, SHA-256 des oracles, des corpus et des fichiers figés). Pour la tranche 2, le générateur
C doit refaire les entrées des deux passages à partir de leurs instants (preuve que seuls ces
instants changent d'un passage à l'autre). Pour les autres oracles, le générateur C est lancé une
fois et ses entrées comparées, fonction par fonction, à celles du Rust (preuve unique).

    python3 -I station/geler_oracles.py <BUILD> <oracles Rust> <dossier du gel> [oracle…]

Avec une liste d'oracles, seuls ceux-là sont refaits ; les sommes des autres, déjà dans le dossier,
sont gardées telles quelles (vérifiées contre l'ancien LISEZ-MOI.md) et le LISEZ-MOI.md est récrit.

Fonctions mises à part (SPECIAUX) : `exclues` (retirées du corpus avant les sommes : sorties qui
changent d'un passage à l'autre) et `sorties_seules` (entrées propres au passage, sorties
identiques) ; chacune avec sa raison, écrite dans le LISEZ-MOI.md.

Socle (station-socle : oracle Rust `station-oracle`, programme d'essai C `test_station`) : corpus en
trois morceaux (station/gel_oracles.sh), sous un espace de processus à part (numéro de processus 1,
lu par deux familles) ; la famille `etats` tourne aux deux passages sous l'horloge figée. Les
fichiers que son générateur lit en place (SOCLE_LUS) ont leurs SHA-256 dans station-socle.lus.

Mises à jour (station-majour : station-majour-oracle, test_station_majour) : corpus en trois
morceaux (station/gel_oracles.sh), la famille `rxjob` sous l'horloge figée aux deux passages ; le
faux exécutable que l'oracle compile pendant son passage est un artefact figé (MAJOUR_LUS, SHA-256
dans station-majour.lus), relu par le générateur C.
"""
import datetime
import hashlib
import os
import subprocess
import sys

ORACLES = ['station-miseenroute', 'station-appairage', 'station-rinex', 'station-cli', 'station-chaines',
           'station-diag', 'station-reseau', 'station-socle', 'station-majour']
# Noms qui ne suivent pas la règle <oracle>-oracle (Rust) et test_<oracle> (C).
RUST_PROG = {'station-socle': 'station-oracle'}
C_PROG = {'station-socle': 'test_station'}
# Fichiers lus en place par le générateur C du socle (racine du dépôt) : leurs SHA-256, relevées au
# gel dans station-socle.lus, sont vérifiées avant chaque rejeu.
SOCLE_LUS = ['deploy/station/station.example.toml', 'crates/gnss-engine/tests/data/tlsg-galileo-extrait.rnx',
             'c_port/station/tests/gel-socle/station-master-quatre-recepteurs.toml',
             'c_port/station/tests/gel-socle/chaines-brutes.txt', 'c_port/station/tests/gel-socle/generique.txt',
             'c_port/station/tests/gel-socle/gzip-flate2.bin',
             'c_port/station/tests/gel-socle/ign-calcul-gnss-en-ligne.txt',
             'c_port/station/tests/gel-socle/rtklib.pos']
# Artefacts figés lus par le générateur C des mises à jour : le faux exécutable compilé par l'oracle
# (`faux()` de m_manualupd.rs : `cc -O1` de faux.c), relevé dans le corpus Rust.
MAJOUR_LUS = ['c_port/station-majour/tests/gel-majour/faux-exe.bin', 'c_port/station-majour/tests/gel-majour/faux.c']
LUS = {'station-socle': SOCLE_LUS, 'station-majour': MAJOUR_LUS}
SPECIAUX = {
    'station-socle': {
        'sorties_seules': {
            'st_garde_oubli': 'l\'entrée porte un jeton tiré au hasard par l\'oracle Rust à chaque passage '
                              '(OsRng) ; le générateur C tire les siens d\'un tirage à part ; les sorties '
                              'n\'en dépendent pas',
        },
    },
    'station-diag': {
        'exclues': {
            'sd_bk_archive': 'clés age et archive chiffrée tirées au hasard par l\'oracle Rust à chaque '
                             'passage ; vérifiée sans Rust par l\'aller-retour de '
                             'station-diag/tests/c_bk_archive.c : chiffrer, lister, restaurer et '
                             'refuser, sur les mêmes 40 arborescences que l\'oracle',
        },
        'sorties_seules': {
            'sd_bk_run': 'l\'entrée porte une clé publique age tirée au hasard, par l\'oracle Rust '
                         'comme par le générateur C ; les sorties n\'en dépendent pas',
        },
    },
}
HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FT = '/usr/lib/x86_64-linux-gnu/faketime/libfaketimeMT.so.1'


def sha(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def sommes(corpus, blocs=None):
    cmd = [sys.executable, '-I', os.path.join(HERE, 'tools/gel_sommes.py')]
    if blocs:
        cmd += ['--blocs', blocs]
    return subprocess.run(cmd + [corpus], check=True, capture_output=True, text=True).stdout


def lignes(s):
    return {l.split('\t')[0]: l.split('\t')[1:] for l in s.splitlines()}


def instants(corpus):
    out, decl = [], None
    with open(corpus, 'rb') as f:
        for l in f:
            n, i, _ = l.split(b'\t', 2)
            if n == b'srx_sigqual':
                ident = bytes.fromhex(i.split(b' ')[1][1:].decode()).decode()
                out.append(f'sigqual {ident[2:].split("-")[0]} 1797508800')
            elif n == b'srx_declare' and decl is None:
                decl = 'declare 1797510600000'
            elif n in (b'srx_run', b'srx_run_long'):
                out.append('run ' + i.split(b' ', 1)[0].decode())
    out.insert(1, decl)
    return '\n'.join(out) + '\n'


def filtrer(corpus, exclues):
    """Retire du corpus les fonctions exclues (sur place)."""
    if not exclues:
        return
    tmp = corpus + '.f'
    with open(corpus, 'rb') as f, open(tmp, 'wb') as g:
        for l in f:
            if l.split(b'\t', 1)[0].decode() not in exclues:
                g.write(l)
    os.replace(tmp, corpus)


def rust_prog(o):
    return RUST_PROG.get(o, o + '-oracle')


def figes_de(o):
    return ('.sommes.tsv', '.blocs.tsv') + (('.instants',) if o == 'station-rinex' else ()) + \
        (('.lus',) if o in LUS else ())


def lus_de(o):
    racine = os.path.dirname(HERE)
    return ''.join(f'{sha(os.path.join(racine, f))}  {f}\n' for f in LUS[o])


def lire_lisez(gel):
    """Tableau et sommes de l'ancien LISEZ-MOI.md (oracles gardés tels quels)."""
    p = os.path.join(gel, 'LISEZ-MOI.md')
    lus, sha_f = {}, {}
    if not os.path.exists(p):
        return lus, sha_f
    with open(p, encoding='utf-8') as f:
        for l in f:
            if l.startswith('- Commit des sources : ') or l.startswith('- Date : '):
                sha_f.setdefault('#entete', []).append(l.strip()[2:])
            elif l.startswith('| `station-') and '-oracle`' in l:
                c = [x.strip().strip('`') for x in l.strip().strip('|').split('|')]
                o = next((k for k, v in RUST_PROG.items() if v == c[0]), c[0][:-len('-oracle')])
                lus[o] = (o, int(c[2]), int(c[3]), c[4], int(c[1]), c[5])
            elif len(l) > 66 and l[64:66] == '  ':
                sha_f[l[66:].strip()] = l[:64]
    return lus, sha_f


def main():
    build, rust, gel = sys.argv[1:4]
    choisis = sys.argv[4:] or ORACLES
    os.makedirs(gel, exist_ok=True)
    tmp = os.path.join(build, 'gel-oracles-geler')
    os.makedirs(tmp, exist_ok=True)
    script = os.path.join(HERE, 'station/gel_oracles.sh')
    anciens, sha_f = lire_lisez(gel)
    for o in ORACLES:
        if o in choisis:
            continue
        if o not in anciens:
            raise SystemExit(f'{o} : pas dans l\'ancien LISEZ-MOI.md, à refaire aussi')
        for suf in figes_de(o):
            f = o + suf
            if sha_f.get(f) != sha(os.path.join(gel, f)):
                raise SystemExit(f'{f} : SHA-256 différente de l\'ancien LISEZ-MOI.md : rien n\'est écrit')
    lus = {}
    for o in choisis:
        sp = SPECIAUX.get(o, {})
        exclues, seules = set(sp.get('exclues', {})), set(sp.get('sorties_seules', {}))
        cps = []
        for p in (1, 2):
            c = os.path.join(tmp, f'{o}-{p}.txt')
            env = dict(os.environ)
            if p == 2 and o != 'station-rinex':
                env.update(LD_PRELOAD=FT, FAKETIME='+25h', FAKETIME_DONT_FAKE_MONOTONIC='1')
            subprocess.run(['sh', script, 'corpus', build, gel, rust, c, o], check=True, env=env)
            filtrer(c, exclues)
            cps.append(c)
        s1, s2 = lignes(sommes(cps[0])), lignes(sommes(cps[1]))
        variables = {'srx_sigqual', 'srx_run', 'srx_run_long'} if o == 'station-rinex' else seules
        if set(s1) != set(s2):
            raise SystemExit(f'{o} : fonctions différentes entre les deux passages : rien n\'est écrit')
        for n in s1:
            if n == '*':
                continue
            if s1[n][0] != s2[n][0] or s1[n][2] != s2[n][2]:
                raise SystemExit(f'{o} : sorties de {n} différentes entre les deux passages : rien n\'est écrit')
            if n not in variables and s1[n][1] != s2[n][1]:
                raise SystemExit(f'{o} : entrées de {n} différentes entre les deux passages : rien n\'est écrit')
        prog = os.path.join(build, C_PROG.get(o, 'test_' + o.replace('-', '_')))
        if o == 'station-rinex':
            for k, c in enumerate(cps):
                ip = os.path.join(tmp, f'instants-{k}')
                with open(ip, 'w') as f:
                    f.write(instants(c))
                g = os.path.join(tmp, f'gen-{k}.txt')
                parts = []
                for part in ('loops', 'declare', 'run'):
                    gp = g + '.' + part
                    subprocess.run([prog, '/dev/null'], check=True, capture_output=True,
                                   env=dict(os.environ, GC_GEL_GENERER=gp, ST_GEL_SEULS=part, ST_GEL_INSTANTS=ip))
                    parts.append(gp)
                with open(g, 'wb') as f:
                    for gp in parts:
                        with open(gp, 'rb') as x:
                            f.write(x.read())
                sg, sc = lignes(sommes(g)), lignes(sommes(c))
                for n in sc:
                    if n != '*' and sg.get(n, [None, None])[1] != sc[n][1]:
                        raise SystemExit(f'{o} : le générateur C ne refait pas les entrées de {n} (passage {k + 1})')
            with open(os.path.join(gel, 'station-rinex.instants'), 'w') as f:
                f.write(instants(cps[0]))
        else:
            # Preuve unique : le générateur C refait les entrées du Rust, fonction par fonction.
            g = os.path.join(tmp, f'{o}-gen.txt')
            subprocess.run([prog, '/dev/null'], check=True, capture_output=True,
                           env=dict(os.environ, GC_GEL_GENERER=g,
                                    ST_GEL_SOCLE=os.path.join(HERE, 'station/tests/gel-socle'),
                                    ST_GEL_RACINE=os.path.dirname(HERE),
                                    ST_FAUX_RCLONE_SAUVEGARDE=os.path.join(HERE, 'station-diag/banc/faux-rclone')))
            filtrer(g, exclues)
            sg = lignes(sommes(g))
            if set(sg) != set(s1):
                raise SystemExit(f'{o} : le générateur C n\'écrit pas les mêmes fonctions que l\'oracle')
            for n in s1:
                if n == '*':
                    continue
                if sg[n][0] != s1[n][0] or (n not in seules and sg[n][1] != s1[n][1]):
                    raise SystemExit(f'{o} : le générateur C ne refait pas les entrées de {n}')
            os.remove(g)
            if o in LUS:
                with open(os.path.join(gel, f'{o}.lus'), 'w') as f:
                    f.write(lus_de(o))
        with open(os.path.join(gel, f'{o}.sommes.tsv'), 'w') as f:
            f.write(sommes(cps[0], os.path.join(gel, f'{o}.blocs.tsv')))
        tot = s1['*']
        lus[o] = (o, int(tot[0]), int(tot[1]), tot[2], len(s1) - 1, sha(os.path.join(rust, rust_prog(o))))
        for c in cps:
            os.remove(c)
    for o in ORACLES:
        if o not in lus:
            lus[o] = anciens[o]
    commit = subprocess.run(['git', 'rev-parse', 'HEAD'], capture_output=True, text=True, cwd=HERE).stdout.strip()
    rustc = subprocess.run(['rustc', '--version'], capture_output=True, text=True).stdout.strip()
    date = datetime.datetime.now(datetime.timezone.utc).strftime('%d/%m/%Y %H:%M UTC')
    figes = sorted(f for f in os.listdir(gel) if f.endswith(('.tsv', '.instants', '.lus')))
    t = ['# Oracles de parité de la Station figés (sortie du Rust, étapes 5 à 8)', '',
         'Écrit par `python3 -I station/geler_oracles.py` (`make geler-oracles-station`, avec le Rust) ;',
         'à relire avec `station/gel-oracles/README.md`. Ne pas modifier à la main.', '',
         f'- Commit des sources : `{commit}`', f'- Date : {date}', f'- Rust : `{rustc}`',
         f'- Oracles refaits à ce gel : {", ".join(choisis)}']
    gardes = [o for o in ORACLES if o not in choisis]
    if gardes:
        t.append(f'- Gardés tels quels du gel précédent ({" ; ".join(sha_f.get("#entete", []))}) : {", ".join(gardes)}')
    t += ['',
         '| Oracle | Fonctions | Cas | Octets du corpus | SHA-256 du corpus | SHA-256 du programme oracle |',
         '| --- | ---: | ---: | ---: | --- | --- |']
    for o in ORACLES:
        _, n, b, h, nf, hp = lus[o]
        t.append(f'| `{rust_prog(o)}` | {nf} | {n} | {b} | `{h}` | `{hp}` |')
    if SPECIAUX:
        t += ['', 'Fonctions mises à part :', '']
        for o, sp in SPECIAUX.items():
            for n, r in sp.get('exclues', {}).items():
                t.append(f'- `{o}` : `{n}` retirée du gel ({r})')
            for n, r in sp.get('sorties_seules', {}).items():
                t.append(f'- `{o}` : `{n}`, sorties seules ({r})')
    t += ['', 'SHA-256 des fichiers figés :', '', '```']
    for f in figes:
        t.append(f'{sha(os.path.join(gel, f))}  {f}')
    t += ['```', '']
    with open(os.path.join(gel, 'LISEZ-MOI.md'), 'w') as f:
        f.write('\n'.join(t))
    for f in os.listdir(tmp):
        os.remove(os.path.join(tmp, f))
    os.rmdir(tmp)
    print('gel des oracles de la Station écrit :', ', '.join(choisis))


if __name__ == '__main__':
    main()

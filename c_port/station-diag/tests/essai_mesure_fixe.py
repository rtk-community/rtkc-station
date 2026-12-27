# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
"""Essai : le cas sd_storage ne dépend pas du remplissage du disque de la machine.

L'alerte d'un volume (« ok », « warning » dès 90 %, « critical » dès 95 %) vient de la place
libre mesurée par statvfs sur le dossier où l'essai écrit son arbre. Si ce dossier est sur le
disque de la machine, l'oracle Rust et le programme d'essai C peuvent voir deux remplissages
différents (le corpus est écrit des heures avant la comparaison) : de faux écarts.

Ici on simule un disque plein à plus de 90 % : un tmpfs de 64 Mio rempli de 60 Mio, monté dans
un espace de noms privé (unshare, rien n'est monté hors de l'essai) et donné comme dossier
temporaire (TMPDIR). L'oracle (groupe system) puis le programme d'essai C (cas sd_storage
seulement) sont lancés comme le Makefile les lance, la commande MESURE devant. Attendu :
- chaque volume mesuré a l'alerte « ok » (le petit dossier dédié est presque vide) ;
- le programme C compare les 80 cas : 0 écart avec l'oracle, 0 échec de ses contrôles propres ;
- les 80 cas sd_storage sont là.

usage : essai_mesure_fixe.py ORACLE TEST DOSSIER [MESURE...]
"""

import json
import os
import re
import subprocess
import sys

NS = r'''
set -eu
dossier=$1 oracle=$2 test=$3; shift 3
plein=$(mktemp -d /tmp/sd-plein.XXXXXX)   # chemin court : l'oracle y ouvre des sockets
menage() { umount "$plein" 2>/dev/null || :; rmdir "$plein" 2>/dev/null || :; }
trap menage EXIT
trap 'menage; trap - EXIT; exit 130' INT
trap 'menage; trap - EXIT; exit 143' TERM
trap 'menage; trap - EXIT; exit 129' HUP
mount -t tmpfs -o size=64m tmpfs "$plein"
dd if=/dev/zero of="$plein/remplissage" bs=1048576 count=60 2>/dev/null
TMPDIR=$plein; export TMPDIR
df -P "$plein" | tail -n 1 > "$dossier/df.txt"
ST_ORACLE_SEULS=system "$@" "$oracle" > "$dossier/corpus-system.txt"
grep '^sd_storage	' "$dossier/corpus-system.txt" > "$dossier/corpus-storage.txt" || true
set +e
# corpus sans cas du moteur des agents, déclaré (sinon les 48 sont exigés : h_agents.c)
SD_AGENTS_CAS=0 "$@" "$test" -q "$dossier/corpus-storage.txt" > "$dossier/test.txt" 2>&1
echo $? > "$dossier/test-code.txt"
'''


def json_hex(champ):
    if not champ.startswith('x'):
        return None
    return json.loads(bytes.fromhex(champ[1:]).decode())


def main():
    if len(sys.argv) < 4:
        print(__doc__, file=sys.stderr)
        return 2
    oracle, test, dossier = (os.path.abspath(a) for a in sys.argv[1:4])
    mesure = sys.argv[4:]
    os.makedirs(dossier, exist_ok=True)
    for f in ('df.txt', 'corpus-system.txt', 'corpus-storage.txt', 'test.txt', 'test-code.txt'):
        try:
            os.unlink(os.path.join(dossier, f))
        except FileNotFoundError:
            pass
    r = subprocess.run(['unshare', '--user', '--map-root-user', '--mount', '--', 'sh', '-c', NS, 'sh',
                        dossier, oracle, test, *mesure])
    if r.returncode != 0:
        print(f'essai mesure fixe : la préparation a échoué (code {r.returncode})')
        return 1
    with open(os.path.join(dossier, 'df.txt')) as f:
        print('disque simulé :', ' '.join(f.read().split()))
    ecarts = []
    cas = 0
    volumes = 0
    with open(os.path.join(dossier, 'corpus-storage.txt')) as f:
        for n, ligne in enumerate(f, 1):
            cas += 1
            v = json_hex(ligne.rstrip('\n').split('\t')[2])
            for d in (v or {}).get('disks', []):
                for x in d.get('volumes', []):
                    if x.get('used_pct') is None:
                        continue
                    volumes += 1
                    if x.get('alert') != 'ok':
                        ecarts.append(f'cas {n}, volume {x.get("mount")!r} : alerte {x.get("alert")!r}, attendu \'ok\'')
    if cas != 80:
        ecarts.append(f'{cas} cas sd_storage dans le corpus, attendu 80')
    if volumes == 0:
        ecarts.append('aucun volume mesuré : l\'essai ne prouve rien')
    with open(os.path.join(dossier, 'test-code.txt')) as f:
        code = f.read().strip()
    with open(os.path.join(dossier, 'test.txt')) as f:
        sortie = f.read().strip()
    # Le corpus ne porte que sd_storage : le programme C signale les autres fonctions « sans cas »
    # et finit en ÉCHEC pour cela seul. On lit donc sa ligne de parité (la passe complète,
    # test-station-diag, garde le contrôle des fonctions sans cas).
    m = re.search(r'^parité : (\d+) cas comparés, (\d+) écarts ; contrôles propres au C : \d+, (\d+) échecs$',
                  sortie, re.M)
    if not m:
        ecarts.append(f'programme d\'essai C : code {code}, pas de ligne de parité ; {sortie[-300:]!r}')
    elif (m[1], m[2], m[3]) != ('80', '0', '0'):
        ecarts.append(f'programme d\'essai C : {m[0]} (attendu 80 cas, 0 écart, 0 échec)')
    for e in ecarts[:10]:
        print('ÉCART', e)
    if len(ecarts) > 10:
        print(f'… et {len(ecarts) - 10} autres')
    print(f'essai mesure fixe : {cas} cas, {volumes} volumes mesurés, {len(ecarts)} écarts')
    return 1 if ecarts else 0


if __name__ == '__main__':
    sys.exit(main())

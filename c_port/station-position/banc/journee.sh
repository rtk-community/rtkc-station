#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# journee.sh <dossier de construction> <dossier> [pas en secondes] : une journée simulée, calculée par
# « rtkc-station --calculer-position », dans un disque en mémoire qui disparaît ensuite. Écrit la durée (le
# calcul passe après tout le reste : sur une machine occupée, seul le temps de processeur se compare) et la
# mémoire de pointe du calcul, puis le résultat.
set -eu
B=$1; D=$2; PAS=${3:-30}
exec sh "$(dirname "$0")/en-memoire.sh" "$D" sh -euc '
  b=$1; pas=$2; d=$3
  "$b/leve-seul" journee "$d" "$pas"
  python3 -I - "$b/rtkc-station" "$d" <<PY
import json, os, resource, subprocess, sys, time
t = time.monotonic()
r = subprocess.run([sys.argv[1], "--calculer-position", sys.argv[2]], env={}, stdin=subprocess.DEVNULL, capture_output=True, text=True)
t = time.monotonic() - t
assert (r.returncode, r.stdout, r.stderr) == (0, "", ""), (r.returncode, r.stdout, r.stderr)
o = json.load(open(sys.argv[2] + "/resultat.json", encoding="utf-8"))
assert not os.path.exists(sys.argv[2] + "/prepare")
u = resource.getrusage(resource.RUSAGE_CHILDREN)
print("calcul : %.1f s, dont %.1f s de processeur, %d Mio au plus" % (t, u.ru_utime + u.ru_stime, u.ru_maxrss // 1024))
print("verdict %s %s ; %s solutions, %s fixées" % (o["verdict"], o["raisons"], o["solutions"], o["fixed"]))
r = subprocess.run([sys.argv[1], "--calculer-position", sys.argv[2] + "/absent"], env={}, capture_output=True, text=True)
assert r.returncode == 2 and r.stderr.count("\n") == 1 and "/" not in r.stderr, r
PY' sh "$B" "$PAS"

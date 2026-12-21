#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# La Station C sans la Station Rust (sortie du Rust, étape 1 : c_port/docs/station-sortie-du-rust.md).
# Copie le commit donné hors du dépôt, en retire crates/station et crates/station-core, pose
# l'ancienne interface (données, pas du Rust) à l'emplacement qu'elle aura à l'étape 3
# (c_port/station-reseau/ui-ancienne, octet pour octet), puis, dans la copie :
#   1. vérifie qu'il ne reste aucun dossier crates/station* ;
#   2. vérifie que les cibles de parité refusent de tourner en le disant (code non nul, message
#      « PARITÉ NON LANCÉE ») : oracle, Station Rust de référence, corpus, banc ;
#   3. lance les cibles demandées (par défaut : normes-station valgrind-station).
#
#   c_port/station/essai_sans_rust.sh [-C <dépôt>] [<commit>] [-- <cible make>…]
#
# Code 0 si tout passe. Journaux dans $TMPDIR/essai-sans-rust-*/journaux (gardés en cas d'échec).
set -uo pipefail
DEPOT="$(git -C "$(dirname "$0")" rev-parse --show-toplevel)"
COMMIT=HEAD
CIBLES=()
while [ $# -gt 0 ]; do
  case "$1" in
    -C) DEPOT="$2"; shift 2 ;;
    --) shift; CIBLES=("$@"); break ;;
    *) COMMIT="$1"; shift ;;
  esac
done
[ ${#CIBLES[@]} -gt 0 ] || CIBLES=(normes-station valgrind-station)
T="$(mktemp -d "${TMPDIR:-/tmp}/essai-sans-rust-XXXXXX")"
J="$T/journaux"; mkdir -p "$J"
E=0
echec() { echo "ÉCHEC $1"; E=$((E + 1)); }
bon() { echo "ok    $1"; }

git -C "$DEPOT" archive "$COMMIT" | tar -x -C "$T" -f - || { echo "copie impossible" >&2; exit 2; }
R="$T"
if [ -d "$R/crates/station-core/src/ui" ] && [ ! -e "$R/c_port/station-reseau/ui-ancienne" ]; then
  mv "$R/crates/station-core/src/ui" "$R/c_port/station-reseau/ui-ancienne"
fi
rm -rf "$R/crates/station" "$R/crates/station-core"
echo "copie de $(git -C "$DEPOT" rev-parse --short "$COMMIT") dans $R, sans crates/station*"

# 1. Plus aucun dossier de la Station Rust.
if compgen -G "$R/crates/station*" >/dev/null; then echec "crates/station* encore là"; else bon "aucun dossier crates/station*"; fi

# 2. Les cibles de parité refusent, en le disant.
for c in oracle-station oracle-station-reseau station-rust-reseau corpus-station-cli banc-station-diag \
         test-station-majour test-station-socle; do
  if make -s -C "$R/c_port" "$c" > "$J/refus-$c.log" 2>&1; then
    echec "$c a réussi sans la Station Rust"
  elif grep -q "PARITÉ NON LANCÉE" "$J/refus-$c.log"; then
    bon "$c refuse : « $(grep -m1 'PARITÉ NON LANCÉE' "$J/refus-$c.log") »"
  else
    echec "$c échoue sans dire pourquoi ($(tail -n1 "$J/refus-$c.log"))"
  fi
done

# 3. Les cibles demandées.
for c in "${CIBLES[@]}"; do
  debut=$(date +%s)
  if make -s -C "$R/c_port" "$c" > "$J/$c.log" 2>&1; then
    bon "$c ($(( $(date +%s) - debut )) s) : $(grep -c 'RÉSULTAT : CONTRÔLES C SEULS RÉUSSIS' "$J/$c.log") programmes d'essai en C seul, $(grep -a 'Station C seule : .* contrôles' "$J/$c.log" | tr '\n' ' ')"
  else
    echec "$c (journal : $J/$c.log)"; tail -n 30 "$J/$c.log"
  fi
done
if [ "$E" = 0 ]; then
  for f in "$J"/*.log; do echo "---- $(basename "$f")"; grep -aE 'RÉSULTAT|contrôles|écarts|^== |aucun|PARITÉ|bibliotheques|warning|error' "$f" | head -n 200; done > "$T.resume"
  rm -rf "$T"
  echo "résumé : $T.resume"
fi
echo "essai sans Rust : $E échec(s)"
[ "$E" = 0 ]

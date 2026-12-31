#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# en-memoire.sh <dossier> <programme> [arguments…] : lance le programme avec, en derniers arguments,
# deux dossiers vides en mémoire : un grand, puis un de 64 Kio. Montés dans un espace privé, ils
# disparaissent avec lui ; <dossier>, créé au besoin, reste vide.
set -eu
[ $# -ge 2 ] || { echo "usage : en-memoire.sh <dossier> <programme> [arguments…]" >&2; exit 2; }
mkdir -p "$1"
exec unshare -rm sh -euc '
  d=$1; shift
  mount -t tmpfs -o size=512m,mode=0700 essai "$d"
  mkdir "$d/grand" "$d/plein"
  mount -t tmpfs -o size=64k,mode=0700 essai "$d/plein"
  exec "$@" "$d/grand" "$d/plein"' sh "$@"

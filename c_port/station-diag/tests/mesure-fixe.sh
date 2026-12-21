#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
#
# mesure-fixe.sh COMMANDE [ARGUMENT...]
#
# Lance COMMANDE avec SD_STOCKAGE_DOSSIER sur un petit système de fichiers neuf (tmpfs de 8 Mio),
# propre à cet appel : le cas sd_storage (oracle Rust et programme d'essai C) y écrit son arbre,
# et la place libre que statvfs y mesure ne dépend que de cet arbre, jamais du remplissage du
# disque de la machine. L'alerte (« ok », « warning », « critical ») reste comparée.
#
# Le tmpfs est monté dans un espace de noms privé (unshare : utilisateur et montages) ; rien
# n'est monté hors de l'appel. COMMANDE tourne ensuite sous l'identité de l'appelant (second
# espace de noms qui rend l'uid et le gid d'origine) : mêmes droits sur les fichiers qu'avant.
set -eu
[ $# -ge 1 ] || { echo "usage : $0 commande [argument...]" >&2; exit 2; }
u=$(id -u)
g=$(id -g)
# Le point de montage est retiré à la sortie, même interrompue (Ctrl-C, TERM, HUP) ; un retrait
# raté ne change pas le code de sortie de COMMANDE.
unshare --user --map-root-user --mount -- true 2>/dev/null || {
    echo "$0 : espaces de noms utilisateur refusés ; sous Ubuntu 24.04 :" \
         "sudo sysctl -w kernel.apparmor_restrict_unprivileged_userns=0" >&2
    exit 1
}
exec unshare --user --map-root-user --mount -- sh -eu -c '
u=$1 g=$2; shift 2
d=$(mktemp -d /tmp/sd-mesure.XXXXXX)
menage() { umount "$d" 2>/dev/null || :; rmdir "$d" 2>/dev/null || :; }
trap menage EXIT
trap '\''menage; trap - EXIT; exit 130'\'' INT
trap '\''menage; trap - EXIT; exit 143'\'' TERM
trap '\''menage; trap - EXIT; exit 129'\'' HUP
mount -t tmpfs -o size=8m,mode=0700 tmpfs "$d"
SD_STOCKAGE_DOSSIER=$d
export SD_STOCKAGE_DOSSIER
set +e
unshare --user --map-user="$u" --map-group="$g" -- "$@"
r=$?
exit $r
' sh "$u" "$g" "$@"

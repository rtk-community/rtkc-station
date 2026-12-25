#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# RTKC Station, image système : adresse de la Station et mot de passe d'origine de sa page, écrits
# au-dessus de l'écran de connexion. Revus toutes les 15 secondes, réaffichés seulement s'ils
# changent. Le mot de passe d'origine n'est plus rappelé une fois la Station configurée.
set -uo pipefail
SORTIE=/run/issue.d/50-rtkc.issue

texte() {
  local ip
  ip="$(ip -4 -o addr show scope global 2>/dev/null | awk '{ sub(/\/.*/, "", $4); print $4; exit }')"
  echo "=== RTKC Station ==="
  if [ -z "$ip" ]; then
    echo "Pas de réseau : branchez le câble Ethernet."
  else
    echo "Page web : http://$(cat /proc/sys/kernel/hostname).local:8080 ou http://$ip:8080"
  fi
  if [ ! -e /etc/rtkc-station/station.toml ]; then
    echo "Mot de passe de la page, au premier accès : admin"
  fi
  echo
}

mkdir -p "${SORTIE%/*}"
ancien=""
while :; do
  nouveau="$(texte)"
  if [ "$nouveau" != "$ancien" ]; then
    printf '%s\n\n' "$nouveau" > "$SORTIE"
    agetty --reload
    ancien="$nouveau"
  fi
  sleep 15
done

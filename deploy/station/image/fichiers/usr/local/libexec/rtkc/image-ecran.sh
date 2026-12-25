#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# RTKC Station, image système : écran d'accueil (tty1) tant qu'aucun compte Linux n'existe.
# Il montre l'adresse de la Station et le code de son assistant (être devant la machine suffit
# pour le lire : aucun compte n'est nécessaire), et propose de créer un compte Linux, facultatif.
# Dès qu'un compte existe, ce programme s'arrête et l'écran de connexion habituel prend sa place.
set -uo pipefail

compte_existe() { getent passwd | awk -F: '$3 >= 1000 && $3 < 60000 { t = 1 } END { exit !t }'; }

accueil() {
  local ip code=""
  ip="$(ip -4 -o addr show scope global 2>/dev/null | awk '{ sub(/\/.*/, "", $4); print $4; exit }')"
  printf '\033[H\033[2J'
  echo "=== RTKC Station ==========================================================="
  echo
  if [ -z "$ip" ]; then
    echo "  Pas de réseau : branchez le câble Ethernet."
  else
    echo "  Depuis un ordinateur ou un téléphone du même réseau, ouvrez :"
    echo "      http://$(cat /proc/sys/kernel/hostname).local:8080"
    echo "  ou  http://$ip:8080"
  fi
  echo
  if [ ! -e /etc/rtkc-station/station.toml ]; then
    code="$(journalctl -b -u rtkc-station -o cat --no-pager 2>/dev/null \
      | grep -oE 'code [A-HJ-NP-Z2-9]{5}-[A-HJ-NP-Z2-9]{5}' | tail -n 1 | cut -d' ' -f2)"
    echo "  Code de l'assistant : ${code:-la Station démarre (2 minutes au plus)…}"
    echo
  fi
  echo "  Facultatif : touche Entrée pour créer un compte Linux (clavier français)."
}

creer_compte() {
  local nom mdp mdp2 g
  echo
  read -r -p "  Nom du compte [station] : " nom || return
  nom="${nom:-station}"
  if ! [[ "$nom" =~ ^[a-z_][a-z0-9_-]{0,30}$ ]] || getent passwd "$nom" >/dev/null || getent group "$nom" >/dev/null; then
    echo "  Nom refusé : minuscules, chiffres, - ou _, et pas un nom déjà pris."; sleep 4; return
  fi
  read -r -s -p "  Mot de passe (10 caractères au moins) : " mdp || return; echo
  if [ "${#mdp}" -lt 10 ]; then echo "  Trop court : rien n'est créé."; sleep 4; return; fi
  read -r -s -p "  Encore une fois : " mdp2 || return; echo
  if [ "$mdp" != "$mdp2" ]; then echo "  Les deux sont différents : rien n'est créé."; sleep 4; return; fi
  # Mot de passe d'abord chiffré : le compte n'existe jamais sans lui.
  mdp="$(printf '%s' "$mdp" | openssl passwd -6 -stdin)" || return
  useradd -m -s /bin/bash -U -p "$mdp" "$nom" || { echo "  Création impossible."; sleep 4; return; }
  for g in sudo dialout systemd-journal; do usermod -aG "$g" "$nom"; done
  printf '# Compte créé à l'"'"'écran avec un mot de passe.\nPasswordAuthentication yes\n' \
    > /etc/ssh/sshd_config.d/05-rtkc-mot-de-passe.conf
  systemctl enable --now ssh.service
}

until compte_existe; do
  accueil
  # Écran rafraîchi toutes les 15 s (adresse, code) tant que personne ne touche au clavier.
  if read -r -t 15 _; then creer_compte; fi
done

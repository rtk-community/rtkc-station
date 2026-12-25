#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# RTKC Station, image système : premier démarrage de la carte.
#
#   image-premier-demarrage.sh                 lancé par rtkc-premier-demarrage.service
#   image-premier-demarrage.sh --lire FICHIER  essai : lit et contrôle un rtkc-station.txt, écrit
#                                              les valeurs retenues, ne change rien
#
# Une seule fois : partition du système agrandie à toute la carte, clés d'hôte SSH de cette carte.
# À chaque démarrage : si /boot/firmware/rtkc-station.txt existe (facultatif, posé depuis un
# ordinateur), clé SSH ajoutée au compte basegnss, nom de la machine ; puis le fichier est effacé.
# Aucun mot de passe n'est accepté dans ce fichier.
set -euo pipefail

FAIT=/var/lib/rtkc-image/premier-demarrage-fait
TXT=/boot/firmware/rtkc-station.txt

log() { echo "$*" >&2; }   # journal du service

# Remplit U_CLE, U_MACHINE ; rend 1, avec la raison, si une valeur est refusée.
lire_reglages() {
  local f="$1" ligne cle val n=0
  U_CLE=""; U_MACHINE=""
  if [ ! -f "$f" ] || [ "$(stat -c %s -- "$f")" -gt 65536 ]; then log "fichier absent ou trop gros"; return 1; fi
  while IFS= read -r ligne || [ -n "$ligne" ]; do
    n=$((n + 1))
    ligne="${ligne%$'\r'}"                               # fin de ligne Windows
    if [ "$n" = 1 ]; then ligne="${ligne#$'\xef\xbb\xbf'}"; fi   # marque du Bloc-notes
    case "$ligne" in ''|'#'*) continue ;; *=*) ;; *) log "ligne $n refusée : pas de « = »"; return 1 ;; esac
    cle="${ligne%%=*}"; val="${ligne#*=}"
    cle="${cle//[[:space:]]/}"
    val="${val#"${val%%[![:space:]]*}"}"; val="${val%"${val##*[![:space:]]}"}"
    case "$cle" in
      cle_ssh) U_CLE="$val" ;;
      nom_machine) U_MACHINE="$val" ;;
      *) log "ligne $n refusée : réglage inconnu (cle_ssh et nom_machine seulement ; jamais de mot de passe)"; return 1 ;;
    esac
  done < "$f"
  if [ -n "$U_CLE" ]; then
    # Une clé publique seule, sans option devant ; ssh-keygen confirme qu'elle est lisible.
    if ! [[ "$U_CLE" =~ ^(ssh-|ecdsa-sha2-|sk-)[a-z0-9@.-]+\ [A-Za-z0-9+/]+=*(\ [[:print:]]*)?$ ]] \
       || ! ssh-keygen -l -f /dev/stdin <<< "$U_CLE" >/dev/null 2>&1; then
      log "cle_ssh refusée : contenu du fichier .pub attendu, sur une ligne (« ssh-ed25519 AAAA… »)"; return 1
    fi
  fi
  if [ -n "$U_MACHINE" ] && ! [[ "$U_MACHINE" =~ ^[a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?$ ]]; then
    log "nom_machine refusé : minuscules, chiffres et - (63 caractères au plus)"; return 1
  fi
  if [ -z "$U_CLE" ] && [ -z "$U_MACHINE" ]; then log "ni cle_ssh ni nom_machine : rien à faire"; return 1; fi
}

if [ "${1:-}" = --lire ]; then
  lire_reglages "${2:?fichier}" || exit 1
  printf 'cle_ssh=%s\nnom_machine=%s\n' "${U_CLE:+oui}" "$U_MACHINE"
  exit 0
fi

agrandir_racine() {
  local src disque part rc=0
  src="$(findmnt -no SOURCE /)"
  disque="$(lsblk -no PKNAME "$src" | head -n 1)"
  part="$(cat "/sys/class/block/$(basename "$src")/partition")"
  # growpart rend 1 quand il n'y a rien à agrandir.
  growpart "/dev/$disque" "$part" || rc=$?
  if [ "$rc" -gt 1 ]; then return 1; fi
  resize2fs "$src"
}

poser_cle() {
  # shellcheck disable=SC2016  # développé par le sh du compte
  runuser -u basegnss -- sh -euc 'umask 077; mkdir -p "$1/.ssh"; printf "%s\n" "$2" >> "$1/.ssh/authorized_keys"' \
    sh "$(getent passwd basegnss | cut -d: -f6)" "$U_CLE"
}

if [ ! -e "$FAIT" ]; then
  agrandir_racine || log "partition non agrandie : la place restante de la carte n'est pas utilisée"
  ssh-keygen -A
  install -d -m 0755 "$(dirname "$FAIT")"
  : > "$FAIT"
fi

[ -e "$TXT" ] || exit 0
if lire_reglages "$TXT"; then
  if [ -n "$U_CLE" ]; then
    if poser_cle; then log "clé SSH ajoutée au compte basegnss"; else log "clé SSH non ajoutée (raison ci-dessus)"; fi
  fi
  if [ -n "$U_MACHINE" ]; then
    echo "$U_MACHINE" > /etc/hostname
    echo "$U_MACHINE" > /proc/sys/kernel/hostname || true
    sed -i "s/^127\.0\.1\.1[[:space:]].*/127.0.1.1\t$U_MACHINE/" /etc/hosts
    log "nom de la machine : $U_MACHINE"
  fi
else
  log "rtkc-station.txt refusé (raison ci-dessus) : rien n'a changé"
fi
rm -f -- "$TXT"
sync

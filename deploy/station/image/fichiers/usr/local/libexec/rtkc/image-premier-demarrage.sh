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
# ordinateur), compte Linux créé avec sa clé SSH, SSH allumé, nom de la machine ; puis le fichier
# est effacé. Aucun mot de passe n'est accepté dans ce fichier.
set -euo pipefail

FAIT=/var/lib/rtkc-image/premier-demarrage-fait
TXT=/boot/firmware/rtkc-station.txt

log() { echo "$*" >&2; }   # journal du service

# Remplit U_NOM, U_CLE, U_MACHINE ; rend 1, avec la raison, si une valeur est refusée.
lire_reglages() {
  local f="$1" ligne cle val n=0 uid
  U_NOM=station; U_CLE=""; U_MACHINE=""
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
      utilisateur) U_NOM="${val:-station}" ;;
      cle_ssh) U_CLE="$val" ;;
      nom_machine) U_MACHINE="$val" ;;
      *) log "ligne $n refusée : réglage inconnu (cle_ssh, utilisateur et nom_machine seulement ; jamais de mot de passe)"; return 1 ;;
    esac
  done < "$f"
  if ! [[ "$U_NOM" =~ ^[a-z_][a-z0-9_-]{0,30}$ ]]; then
    log "utilisateur refusé : minuscules, chiffres, - ou _ (31 caractères au plus)"; return 1
  fi
  uid="$(getent passwd "$U_NOM" | cut -d: -f3)" || uid=""
  if [ -n "$uid" ] && { [ "$uid" -lt 1000 ] || [ "$uid" -ge 60000 ]; }; then
    log "utilisateur refusé : $U_NOM est un compte du système"; return 1
  fi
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
  printf 'utilisateur=%s\ncle_ssh=%s\nnom_machine=%s\n' "$U_NOM" "${U_CLE:+oui}" "$U_MACHINE"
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

creer_compte() {
  local maison g regle="/etc/sudoers.d/50-rtkc-image"
  if ! getent passwd "$U_NOM" >/dev/null; then
    useradd -m -s /bin/bash -U "$U_NOM"          # sans mot de passe : connexion par clé seulement
    # La clé est le seul secret de ce compte : sudo ne peut pas demander de mot de passe.
    printf '%s ALL=(ALL:ALL) NOPASSWD: ALL\n' "$U_NOM" > "$regle.nouveau"
    chmod 0440 "$regle.nouveau"
    visudo -cqf "$regle.nouveau"
    mv -f "$regle.nouveau" "$regle"
    log "compte $U_NOM créé"
  fi
  for g in sudo dialout systemd-journal; do usermod -aG "$g" "$U_NOM"; done
  maison="$(getent passwd "$U_NOM" | cut -d: -f6)"
  runuser -u "$U_NOM" -- sh -euc 'umask 077; mkdir -p "$1/.ssh"; printf "%s\n" "$2" >> "$1/.ssh/authorized_keys"' sh "$maison" "$U_CLE"
  systemctl enable ssh.service
  systemctl --no-block start ssh.service || log "SSH démarrera au prochain allumage"
  log "clé SSH ajoutée au compte $U_NOM, SSH allumé"
}

if [ ! -e "$FAIT" ]; then
  agrandir_racine || log "partition non agrandie : la place restante de la carte n'est pas utilisée"
  ssh-keygen -A
  install -d -m 0755 "$(dirname "$FAIT")"
  : > "$FAIT"
fi

[ -e "$TXT" ] || exit 0
if lire_reglages "$TXT"; then
  if [ -n "$U_CLE" ]; then creer_compte; fi
  if [ -n "$U_MACHINE" ]; then
    echo "$U_MACHINE" > /etc/hostname
    echo "$U_MACHINE" > /proc/sys/kernel/hostname || true
    sed -i "s/^127\.0\.1\.1[[:space:]].*/127.0.1.1\t$U_MACHINE/" /etc/hosts
    log "nom de la machine : $U_MACHINE"
  fi
else
  log "rtkc-station.txt refusé (raison ci-dessus) : rien n'a été créé"
fi
rm -f -- "$TXT"
sync

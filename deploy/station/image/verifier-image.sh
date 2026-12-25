#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# RTKC Station : contrôle d'une image système construite, ou d'une arborescence.
#
#   sudo verifier-image.sh --image <fichier.img> --carte <raspberry-pi|orange-pi-zero3>
#   verifier-image.sh --racine <dossier> [--ignorer-comptes a,b]      # essai-local.sh
#
# Rend 0 si tout est bon ; chaque contrôle écrit [OK] ou [ÉCHEC] avec sa raison.
# shellcheck disable=SC2034,SC2016  # contrôles : chaînes passées à eval
set -uo pipefail
# shellcheck source=deploy/station/image/commun.sh
. "$(dirname "$0")/commun.sh"

IMAGE=""; R=""; CARTE=""; IGNORER=","
while [ $# -gt 0 ]; do
  case "$1" in
    --image) IMAGE="${2:?}"; shift ;;
    --racine) R="${2:?}"; shift ;;
    --carte) CARTE="${2:?}"; shift ;;
    --ignorer-comptes) IGNORER=",${2:?},"; shift ;;
    *) echo "option inconnue : $1" >&2; exit 2 ;;
  esac
  shift
done

ECHECS=0; CONTROLES=0
si() { # <condition> <ce qui est contrôlé>
  CONTROLES=$((CONTROLES + 1))
  if eval "$1"; then printf '[OK] %s\n' "$2"; else ECHECS=$((ECHECS + 1)); printf '[ÉCHEC] %s\n' "$2"; fi
}

if [ -n "$IMAGE" ]; then
  case "$CARTE" in raspberry-pi|orange-pi-zero3) ;; *) echo "--carte attendu" >&2; exit 2 ;; esac
  R="$(mktemp -d)"
  trap 'umount "$R/boot/firmware" 2>/dev/null; umount "$R" 2>/dev/null; rmdir "$R"' EXIT
  mapfile -t P < <(sfdisk -J "$IMAGE" | python3 -I -c 'import json,sys
for p in json.load(sys.stdin)["partitiontable"]["partitions"]: print(p["start"] * 512, p["size"] * 512)')
  [ "${#P[@]}" = 2 ] || { echo "image : 2 partitions attendues" >&2; exit 1; }
  mount -o ro,loop,noload,offset="${P[1]% *}",sizelimit="${P[1]#* }" "$IMAGE" "$R" || exit 1
  mount -o ro,loop,offset="${P[0]% *}",sizelimit="${P[0]#* }" "$IMAGE" "$R/boot/firmware" || exit 1
fi
[ -d "$R/etc" ] || { echo "--image ou --racine attendu" >&2; exit 2; }
echo "== contrôle : ${IMAGE:-$R}"
if [ -f "$R/etc/rtkc-image" ]; then sed 's/^/   /' "$R/etc/rtkc-image"; fi

# Système
si 'grep -qx "VERSION_CODENAME=$DEBIAN_SUITE" "$R/etc/os-release"' "système Debian 13 ($DEBIAN_SUITE)"

# Comptes : un seul ouvert, celui de la fiche, avec le mot de passe de la fiche
ouverts="$(awk -F: '$2 !~ /^[!*]/ { printf "%s ", $1 }' "$R/etc/shadow")"
si '[ "$ouverts" = "$COMPTE " ]' "un seul compte ouvert, $COMPTE (trouvé : $ouverts)"
personnes="$(awk -F: -v i="$IGNORER" '$3 >= 1000 && $3 < 60000 && !index(i, "," $1 ",") { printf "%s ", $1 }' "$R/etc/passwd")"
si '[ "$personnes" = "$COMPTE " ]' "aucun autre compte de personne (trouvé : $personnes)"
IFS=: read -r _ chiffre change _ dure _ inactif expire _ < <(grep "^$COMPTE:" "$R/etc/shadow")
si '[ "$(printf %s "$MOT_DE_PASSE" | openssl passwd -6 -stdin -salt "$(cut -d\$ -f3 <<< "$chiffre")")" = "$chiffre" ]' "$COMPTE : mot de passe de la fiche"
si '[ "${change:-0}" -gt 0 ] && [ "${dure:-99999}" -ge 99999 ] && [ -z "$inactif$expire" ]' "$COMPTE : mot de passe non expiré"
dans_groupe() { grep -Eq "^$1:.*[:,]$COMPTE(,|\$)" "$R/etc/group"; }
si 'dans_groupe sudo && dans_groupe systemd-journal && dans_groupe dialout' "$COMPTE : sudo, journal et ports série"
si '! grep -rqsE "^[^#]*(NOPASSWD|!authenticate)" "$R/etc/sudoers" "$R/etc/sudoers.d"' "sudo demande toujours le mot de passe"

# SSH
sshd_val() { # première valeur lue par sshd (dossier .d d'abord)
  awk -v k="$1" 'tolower($1) == k { print tolower($2); exit }' "$R"/etc/ssh/sshd_config.d/*.conf "$R/etc/ssh/sshd_config"
}
allume() { compgen -G "$R/etc/systemd/system/*.wants/$1" >/dev/null; }
si '[ "$(sshd_val permitrootlogin)" = no ]' "SSH : root refusé"
si '[ "$(sshd_val passwordauthentication)" = yes ]' "SSH : mot de passe accepté"
si '[ "$(sshd_val maxauthtries)" -le 3 ]' "SSH : trois essais au plus par connexion"
si '! compgen -G "$R/etc/ssh/ssh_host_*" >/dev/null' "aucune clé d'hôte SSH (chaque carte tire les siennes)"
si '[ -z "$(find "$R/root" "$R/home" -name "authorized_keys*" 2>/dev/null)" ]' "aucune clé SSH autorisée"

# Identité de la machine
si '[ -f "$R/etc/machine-id" ] && [ ! -s "$R/etc/machine-id" ]' "identifiant de machine vide (tiré au premier démarrage)"
si '[ ! -f "$R/var/lib/dbus/machine-id" ] && [ ! -e "$R/var/lib/systemd/random-seed" ] && [ ! -e "$R/var/lib/systemd/credential.secret" ]' "aucun autre identifiant ni secret figé"
si '[ "$(cat "$R/etc/hostname")" = rtkc-station ]' "nom de la machine : rtkc-station"

# Services
for u in rtkc-station.service rtkc-station-power.path rtkc-station-os.path \
         rtkc-pare-feu.service rtkc-pare-feu-config.path rtkc-pare-feu-surveiller.timer \
         systemd-timesyncd.service systemd-networkd.service systemd-resolved.service \
         rtkc-premier-demarrage.service rtkc-ecran.service \
         ssh.service getty@tty1.service apt-daily.timer apt-daily-upgrade.timer; do
  si "allume $u" "service allumé : $u"
done
si 'grep -qx "MulticastDNS=yes" "$R/etc/systemd/resolved.conf.d/50-rtkc.conf" && grep -qx "MulticastDNS=yes" "$R/etc/systemd/network/20-filaire.network"' "nom rtkc-station.local annoncé"
si 'grep -qx "DHCP=ipv4" "$R/etc/systemd/network/20-filaire.network" && grep -qx "IPv6AcceptRA=no" "$R/etc/systemd/network/20-filaire.network"' "aucune adresse IPv6 publique"
si 'grep -qx "Storage=persistent" "$R/etc/systemd/journald.conf.d/50-rtkc.conf" && grep -q "^SystemMaxUse=" "$R/etc/systemd/journald.conf.d/50-rtkc.conf"' "journal gardé sur la carte, taille bornée"

# Pare-feu
nf="$R/etc/rtkc/pare-feu.nft"
si 'grep -Eq "hook input .*policy drop" "$nf"' "pare-feu : tout ce qui entre est refusé par défaut"
si 'grep -q 8080 "$nf" && grep -q 5353 "$nf"' "pare-feu : interface et nom .local ouverts au réseau local"
si 'grep -Eq "ip saddr @lan4 tcp dport \{ 22 \} accept" "$nf" && ! grep -E "dport.*[{ ,]22[ ,}].*accept" "$nf" | grep -vq "saddr @lan"' "pare-feu : SSH ouvert au réseau local, et à lui seul"

# Mises à jour
si '[ -x "$R/usr/bin/unattended-upgrade" ] && grep -q "^APT::Periodic::Unattended-Upgrade \"1\";" "$R/etc/apt/apt.conf.d/52rtkc"' "correctifs de Debian automatiques"
si 'grep -q "^Unattended-Upgrade::Automatic-Reboot \"false\";" "$R/etc/apt/apt.conf.d/52rtkc" && grep -q "^Unattended-Upgrade::Package-Blacklist.*linux-image-" "$R/etc/apt/apt.conf.d/52rtkc"' "correctifs : ni redémarrage ni noyau remplacé seuls"

# Station
si '[ -x "$R/usr/local/bin/rtkc-station" ] && [ ! -L "$R/usr/local/bin/rtkc-station" ]' "Station installée"
si 'grep -qx "ExecStart=/usr/local/libexec/rtkc/station-launcher.sh /usr/local/bin/rtkc-station" "$R/etc/systemd/system/rtkc-station.service"' "service de la Station par le lanceur des mises à jour"
si 'grep -Eq "^rtkc:.*nologin$" "$R/etc/passwd" && grep -Eq "^dialout:.*[:,]rtkc(,|$)" "$R/etc/group"' "compte de service sans connexion, avec accès aux ports série"
si '[ ! -e "$R/etc/rtkc-station/station.toml" ]' "Station sans configuration : assistant au premier démarrage"
si '[ -d "$R/etc/rtkc-station/secrets" ] && [ -z "$(ls -A "$R/etc/rtkc-station/secrets")" ] && [ -z "$(find "$R/var/lib/rtkc-station" -type f)" ]' "aucun secret ni donnée de la Station"
si 'grep -q "^telechargement = false" "$R/etc/rtkc-station/antennes.toml"' "liste des antennes de l'IGS éteinte"

# Rien de secret, rien d'ouvert à tous
cles="$(grep -rlsI -e "PRIVATE KEY-----" "$R/etc" "$R/root" "$R/home" "$R/var/lib" "$R/usr/local" "$R/boot" | tr '\n' ' ')"
si '[ -z "$cles" ]' "aucune clé privée${cles:+ : $cles}"
ecrits="$(find "$R/etc" "$R/usr/local" "$R/var/lib" "$R/boot" -xdev -type f -perm -0002 | head -n 5 | tr '\n' ' ')"
si '[ -z "$ecrits" ]' "aucun fichier modifiable par tous${ecrits:+ : $ecrits}"
B="$R/boot/firmware"
si '[ ! -e "$B/rtkc-station.txt" ] && [ -f "$B/rtkc-station.txt.exemple" ]' "rtkc-station.txt absent, son modèle présent"

if [ -n "$IMAGE" ]; then
  for k in $(cd "$R/lib/modules" && echo *); do
    for m in ftdi_sio cdc_acm cp210x ch341 pl2303; do
      si 'grep -Eq "/${m/_/[-_]}[.]ko" "$R/lib/modules/$k/modules.dep" "$R/lib/modules/$k/modules.builtin"' "récepteurs USB : pilote $m ($k)"
    done
  done
  uuid="$(sfdisk --disk-id "$IMAGE")"; uuid="${uuid#0x}"
  case "$CARTE" in
    raspberry-pi)
      si 'grep -q "root=PARTUUID=$uuid-02 " "$B/cmdline.txt"' "démarrage : cmdline.txt vise la partition du système"
      si '[ -s "$B/start4.elf" ] && [ -s "$B/kernel8.img" ] && [ -s "$B/kernel_2712.img" ] && [ -s "$B/initramfs8" ] && [ -s "$B/initramfs_2712" ]' "démarrage : firmware, noyaux et initrd présents"
      si 'grep -qx "dtoverlay=disable-wifi" "$B/config.txt"' "Wi-Fi éteint" ;;
    orange-pi-zero3)
      ext="$R/boot/extlinux/extlinux.conf"
      si 'grep -q "root=PARTUUID=$uuid-02 " "$ext"' "démarrage : extlinux.conf vise la partition du système"
      fichiers="$(awk '$1 ~ /^(linux|initrd|fdt)$/ { print $2 }' "$ext" | sort -u)"
      si '[ -n "$fichiers" ] && (for f in $fichiers; do [ -s "$R$f" ] || exit 1; done)' "démarrage : noyau, initrd et device tree nommés par extlinux.conf présents"
      noyau="$R$(awk '$1 == "linux" { print $2; exit }' "$ext")"
      si '[ "$(tail -c +57 "$noyau" | head -c 4 | tr -d "\0")" = "ARMd" ]' "démarrage : noyau au format lu par U-Boot"
      pos=8196; magie=eGON.BT0
      si '[ "$(tail -c +$((pos + 1)) "$IMAGE" | head -c "${#magie}" | tr -d "\0")" = "$magie" ]' "démarrage : U-Boot à sa place ($magie à $pos)" ;;
  esac
fi

echo "== $CONTROLES contrôles, $ECHECS échec(s)"
[ "$ECHECS" = 0 ]

# shellcheck shell=bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# RTKC Station, image système : étapes communes à toutes les cartes. Lu par construire.sh et par
# essai-local.sh ; rien ne s'exécute au chargement.

DEBIAN_SUITE="${DEBIAN_SUITE:-trixie}"
DEBIAN_MIROIR="${DEBIAN_MIROIR:-http://deb.debian.org/debian}"
DEBIAN_SECURITE="${DEBIAN_SECURITE:-http://deb.debian.org/debian-security}"
DEBIAN_SECTIONS="${DEBIAN_SECTIONS:-main non-free-firmware}"

# Le strict nécessaire : pas de bureau, pas de Wi-Fi, pas de serveur de courriel.
PAQUETS_COMMUNS=(
  apt systemd-sysv systemd-resolved systemd-timesyncd udev dbus
  openssh-server sudo nftables python3 curl ca-certificates openssl
  cloud-guest-utils fdisk e2fsprogs dosfstools initramfs-tools kmod zstd
  iproute2 iputils-ping less nano procps usbutils xz-utils
  console-setup keyboard-configuration unattended-upgrades
)

# Compte d'origine, le même sur toutes les images et écrit dans la fiche (choix du projet) : le
# changement n'est pas imposé, docs/images.md le conseille.
COMPTE=basegnss
MOT_DE_PASSE='basegnss!'

dire()   { printf '\033[1;36m==> %s\033[0m\n' "$*"; }
mourir() { printf '\033[1;31mxx  %s\033[0m\n' "$*" >&2; exit 1; }

# --- chroot -----------------------------------------------------------------------------------
monter_chroot() {
  local r="$1"
  mountpoint -q "$r/proc" || mount -t proc proc "$r/proc"
  mountpoint -q "$r/sys" || mount -t sysfs -o ro sysfs "$r/sys"
  mountpoint -q "$r/dev" || mount --rbind /dev "$r/dev"
  mount --make-rslave "$r/dev"
  mountpoint -q "$r/run" || mount -t tmpfs tmpfs "$r/run"
  # Résolution de noms pendant la construction seulement (remplacée par nettoyer).
  rm -f "$r/etc/resolv.conf"
  cp -L /etc/resolv.conf "$r/etc/resolv.conf"
}

demonter_chroot() {
  local r="$1" m
  for m in run dev sys proc; do
    if mountpoint -q "$r/$m"; then umount -R "$r/$m" 2>/dev/null || umount -lR "$r/$m"; fi
  done
}

# Sans les réglages de la machine qui construit (dossiers temporaires, certificats).
dans() {
  local r="$1"; shift
  env -u TMPDIR -u CURL_CA_BUNDLE -u SSL_CERT_FILE -u SSL_CERT_DIR LC_ALL=C.UTF-8 DEBIAN_FRONTEND=noninteractive chroot "$r" "$@"
}

# --- 1. Debian, avec les correctifs de sécurité du jour ----------------------------------------
systeme_de_base() {
  local r="$1"
  dire "Debian $DEBIAN_SUITE arm64 : $DEBIAN_MIROIR"
  mmdebstrap --mode=root --variant=minbase --architectures=arm64 \
    --aptopt='APT::Install-Recommends "false"' --aptopt='Acquire::Retries "3"' \
    --include="$(IFS=,; echo "${PAQUETS_COMMUNS[*]}")" \
    "$DEBIAN_SUITE" "$r" \
    "deb $DEBIAN_MIROIR $DEBIAN_SUITE $DEBIAN_SECTIONS" \
    "deb $DEBIAN_MIROIR $DEBIAN_SUITE-updates $DEBIAN_SECTIONS" \
    "deb $DEBIAN_SECURITE $DEBIAN_SUITE-security $DEBIAN_SECTIONS"
}

# --- 2. Station -------------------------------------------------------------------------------
# $2 : archive déjà vérifiée ; $3 : install.sh du dépôt (celui du paquet publié peut ne pas encore
# connaître --image). Tout le reste (programme, lanceur, service) vient du paquet. $4, pour l'essai
# local : outil du pare-feu déjà téléchargé ; sinon install.sh le prend et vérifie son empreinte.
installer_station() {
  local r="$1" paquet="$2" script="$3" t d
  t="$r/tmp/rtkc-paquet"
  dire "Station : $(basename "$paquet")"
  rm -rf "$t"; mkdir -p "$t"
  tar -xzf "$paquet" -C "$t" --no-same-owner
  d="$(cd "$t" && echo rtkc-station-c-*)"
  if [ ! -x "$t/$d/rtkc-station" ] || [ ! -f "$t/$d/rtkc-station.service" ] || [ ! -f "$t/$d/station-launcher.sh" ]; then
    mourir "paquet de la Station illisible : $paquet"
  fi
  install -m 0755 "$script" "$t/$d/install.sh"
  if [ -n "${4:-}" ]; then install -D -m 0755 "$4" "$t/pare-feu/rtkc-pare-feu"; fi
  dans "$r" bash "/tmp/rtkc-paquet/$d/install.sh" --image --binary "/tmp/rtkc-paquet/$d/rtkc-station"
  install -d -m 0755 "$r/usr/share/doc/rtkc-station-image"
  if [ -d "$t/$d/licences" ]; then cp -r "$t/$d/licences" "$r/usr/share/doc/rtkc-station-image/"; fi
  install -m 0644 "$t/$d/LICENSE" "$r/usr/share/doc/rtkc-station-image/LICENSE"
  rm -rf "$t"
}

# --- 3. Réglages ------------------------------------------------------------------------------
reglages() {
  local r="$1" ici="$2" f m
  dire "Réglages (réseau, heure, journal, pare-feu, premier démarrage)"
  while IFS= read -r f; do
    case "$f" in *.sh) m=0755 ;; *) m=0644 ;; esac
    install -D -m "$m" "$ici/fichiers/$f" "$r/$f"
  done < <(cd "$ici/fichiers" && find . -type f)
  install -d -m 2755 "$r/var/log/journal"
  printf 'XKBMODEL="pc105"\nXKBLAYOUT="fr"\nXKBVARIANT="latin9"\nXKBOPTIONS=""\nBACKSPACE="guess"\n' > "$r/etc/default/keyboard"
  echo rtkc-station > "$r/etc/hostname"
  printf '127.0.0.1\tlocalhost\n127.0.1.1\trtkc-station\n::1\tlocalhost ip6-localhost ip6-loopback\n' > "$r/etc/hosts"
  # Pare-feu de la Station : règles d'avant l'assistant, contrôlées par nft, gardées au démarrage,
  # puis régénérées par rtkc-pare-feu-config.path quand la configuration change.
  install -d -m 0755 "$r/etc/rtkc"
  dans "$r" python3 -I /usr/local/sbin/rtkc-pare-feu --station /etc/rtkc-station/station.toml generer > "$r/etc/rtkc/pare-feu.nft" \
    || mourir "règles du pare-feu non générées"
  dans "$r" nft -c -f /etc/rtkc/pare-feu.nft || mourir "règles du pare-feu refusées par nft"
  dans "$r" systemctl enable rtkc-premier-demarrage.service rtkc-ecran.service \
    systemd-networkd.service systemd-resolved.service systemd-timesyncd.service \
    rtkc-pare-feu.service rtkc-pare-feu-config.path rtkc-pare-feu-surveiller.timer \
    ssh.service getty@tty1.service apt-daily.timer apt-daily-upgrade.timer
  dans "$r" systemctl disable ssh.socket   # ssh.service suffit
  dans "$r" usermod -p '*' root
  # sudo avec mot de passe ; récepteurs sur les ports série ; journal, pour lire le code de l'assistant.
  dans "$r" useradd -m -s /bin/bash -U -G sudo,dialout,systemd-journal \
    -p "$(printf '%s' "$MOT_DE_PASSE" | openssl passwd -6 -stdin)" "$COMPTE"
}

# --- 4. Rien de propre à la machine qui construit, rien de commun à toutes les cartes ----------
nettoyer() {
  local r="$1"
  rm -rf "$r"/var/lib/apt/lists/* "$r"/var/cache/apt/*.bin "$r"/var/cache/apt/archives/*.deb
  rm -f "$r"/etc/ssh/ssh_host_*
  # Vide, et non « uninitialized » : un identifiant neuf est tiré au premier démarrage, sans que
  # systemd remette ses propres choix de services allumés.
  : > "$r/etc/machine-id"
  rm -f "$r/var/lib/dbus/machine-id" "$r/var/lib/systemd/random-seed" "$r/var/lib/systemd/credential.secret"
  rm -rf "$r"/root/.[!.]*history "${r:?}"/tmp/* "${r:?}"/var/tmp/* "$r"/var/log/journal/*
  find "$r/var/log" -type f \( -name '*.log' -o -name '*.gz' \) -delete
  rm -f "$r/etc/resolv.conf"
  ln -s ../run/systemd/resolve/stub-resolv.conf "$r/etc/resolv.conf"
}

# shellcheck shell=bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Raspberry Pi 3B, 3B+, 4 et 5 (arm64), une seule image.
#
# Noyau et firmware de l'archive Raspberry Pi, comme Raspberry Pi OS 13 : le noyau 6.12 de Debian ne
# connaît pas la puce RP1 du Raspberry Pi 5, par laquelle passent son Ethernet et ses ports USB.
# Deux noyaux : rpi-v8 (3B et 4, kernel8.img) et rpi-2712 (5, kernel_2712.img) ; le firmware choisit
# le sien. Tout le reste vient de Debian (préférences APT).

# Clé de l'archive : fichier de pi-gen (l'outil de Raspberry Pi OS) à un commit précis, empreinte
# écrite ici. Clé CF8A 1AF5 02A2 AA2D 763B AE7E 82B1 2992 7FA3 303E.
RPI_CLE_URL=https://raw.githubusercontent.com/RPi-Distro/pi-gen/ac7da68984dee90bee0e581a3dd2af067ec824bd/stage0/00-configure-apt/files/raspberrypi-archive-keyring.pgp
RPI_CLE_SHA256=3a29901549ae65a910de13a32551e6eea7f45ba1fd70f0cb67e5c70d98488071

rpi_reglages() {
  printf 'console=serial0,115200 console=tty1 root=PARTUUID=%s-02 rootfstype=ext4 fsck.repair=yes rootwait\n' "$DISQUE_ID" \
    > "$1/boot/firmware/cmdline.txt"
  cat > "$1/boot/firmware/config.txt" <<'CFG'
# RTKC Station : Raspberry Pi 3B, 3B+, 4 et 5. Le firmware choisit seul le noyau de la carte.
arm_64bit=1
auto_initramfs=1
disable_overscan=1
# Câble Ethernet seulement : Wi-Fi et Bluetooth éteints.
dtoverlay=disable-wifi
dtoverlay=disable-bt
CFG
}

amorcage_installer() {
  local r="$1" cle="$1/usr/share/keyrings/raspberrypi-archive-keyring.pgp" f
  dire "Amorçage Raspberry Pi : noyaux et firmware de l'archive Raspberry Pi"
  curl -fsSL --proto '=https' --retry 3 -o "$cle" "$RPI_CLE_URL"
  echo "$RPI_CLE_SHA256  $cle" | sha256sum -c --quiet || mourir "clé de l'archive Raspberry Pi inattendue"
  chmod 0644 "$cle"
  cat > "$r/etc/apt/sources.list.d/raspi.sources" <<SRC
Types: deb
URIs: http://archive.raspberrypi.com/debian/
Suites: $DEBIAN_SUITE
Components: main
Signed-By: /usr/share/keyrings/raspberrypi-archive-keyring.pgp
SRC
  cat > "$r/etc/apt/preferences.d/50-raspi" <<'PREF'
# De l'archive Raspberry Pi : le noyau et le firmware. Tout le reste vient de Debian.
Package: *
Pin: origin archive.raspberrypi.com
Pin-Priority: 1

Package: raspi-firmware linux-image-*rpi-* linux-base-*rpi-*
Pin: origin archive.raspberrypi.com
Pin-Priority: 990
PREF
  install -d "$r/boot/firmware"
  rpi_reglages "$r"
  dans "$r" apt-get -q update
  dans "$r" apt-get -q -y -o Dpkg::Options::=--force-confold install --no-install-recommends raspi-firmware linux-image-rpi-v8 linux-image-rpi-2712
  # Les noyaux peuvent être configurés avant raspi-firmware, qui copie les initrd dans /boot/firmware :
  # celui du Raspberry Pi 5 manquerait. Refaits tous les deux ici, comme le fait pi-gen.
  dans "$r" update-initramfs -c -k all
  rpi_reglages "$r"   # le paquet du firmware a pu écrire les siens
  for f in kernel8.img kernel_2712.img initramfs8 initramfs_2712 bootcode.bin start.elf fixup.dat start4.elf fixup4.dat \
           bcm2710-rpi-3-b.dtb bcm2710-rpi-3-b-plus.dtb bcm2711-rpi-4-b.dtb bcm2712-rpi-5-b.dtb \
           overlays/disable-wifi.dtbo overlays/disable-bt.dtbo; do
    [ -s "$r/boot/firmware/$f" ] || mourir "partition d'amorçage incomplète : $f absent"
  done
}

amorcage_brut() { :; }   # rien hors des partitions
amorcage_versions() { echo "raspi-firmware=$(dans "$1" dpkg-query -W -f '${Version}' raspi-firmware)"; }

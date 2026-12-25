# shellcheck shell=bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Orange Pi Zero 3 (Allwinner H618) : tout l'amorçage est libre. Noyau Debian (linux-image-arm64),
# menu extlinux tenu à jour par u-boot-menu, U-Boot compilé depuis ses sources et écrit au début du
# disque, hors des partitions : la puce le lit à 8 Kio.
OPI_DTB=allwinner/sun50i-h618-orangepi-zero3.dtb
OPI_CONSOLE=ttyS0,115200
# Pilotes sans lesquels la carte ne sert à rien : microSD, alimentation (AXP313), Ethernet
# (contrôleur puis puce YT8531), USB.
OPI_MODULES="sunxi_mmc axp20x_i2c axp20x_regulator i2c_mv64xxx dwmac_sun8i motorcomm phy_sun4i_usb ehci_platform ohci_platform"
UBOOT_DEFCONFIG=orangepi_zero3_defconfig
UBOOT_BIN=u-boot-sunxi-with-spl.bin
UBOOT_KIO=8
TFA_PLAT=sun50i_h616

# Commits précis (THIRD_PARTY.md § 5). À relever ensemble, puis réessayer sur une vraie carte.
UBOOT_DEPOT=https://github.com/u-boot/u-boot.git
UBOOT_COMMIT=5508406582f6f7120dce0c4b3059819a41788db2   # v2026.10
TFA_DEPOT=https://github.com/ARM-software/arm-trusted-firmware.git
TFA_COMMIT=16868ce4eafdbf7903fcd7eb15429d4e8b258de4     # lts-v2.14.9
NOYAU_PAQUET="${NOYAU_PAQUET:-linux-image-arm64}"

recuperer() { # <dépôt> <commit> <dossier> : ce commit et rien d'autre
  git init -q "$3"
  git -C "$3" fetch -q --depth 1 "$1" "$2"
  git -C "$3" -c advice.detachedHead=false checkout -q FETCH_HEAD
  [ "$(git -C "$3" rev-parse HEAD)" = "$2" ] || mourir "commit inattendu : $1"
}

uboot_construire() {
  local w="$TRAVAIL/uboot" cc=""
  [ "$(uname -m)" = aarch64 ] || cc=aarch64-linux-gnu-
  dire "TF-A ($TFA_PLAT) et U-Boot ($UBOOT_DEFCONFIG)"
  recuperer "$TFA_DEPOT" "$TFA_COMMIT" "$w/tfa"
  recuperer "$UBOOT_DEPOT" "$UBOOT_COMMIT" "$w/u-boot"
  make -s -C "$w/tfa" CROSS_COMPILE="$cc" PLAT="$TFA_PLAT" DEBUG=0 -j"$(nproc)" bl31
  make -s -C "$w/u-boot" CROSS_COMPILE="$cc" "$UBOOT_DEFCONFIG"
  # SCP : pas de programme pour le petit processeur de veille.
  make -s -C "$w/u-boot" CROSS_COMPILE="$cc" BL31="$w/tfa/build/$TFA_PLAT/release/bl31.bin" SCP=/dev/null -j"$(nproc)"
  install -m 0644 "$w/tfa/docs/license.rst" "$1/usr/share/doc/rtkc-station-image/tf-a-license.rst"
  install -m 0644 "$w/u-boot/Licenses/gpl-2.0.txt" "$1/usr/share/doc/rtkc-station-image/u-boot-gpl-2.0.txt"
  mv "$w/u-boot/$UBOOT_BIN" "$TRAVAIL/uboot.bin"
  rm -rf "$w"
  [ $(( UBOOT_KIO * 1024 + $(stat -c %s "$TRAVAIL/uboot.bin") )) -lt $((16 * 1024 * 1024)) ] || mourir "U-Boot trop gros"
}

amorcage_installer() {
  local r="$1" k m
  dire "Amorçage Orange Pi Zero 3 : noyau Debian, $OPI_DTB"
  cat > "$r/etc/default/u-boot" <<CFG
# RTKC Station, Orange Pi Zero 3 : lu par u-boot-update, qui réécrit /boot/extlinux/extlinux.conf à
# chaque mise à jour du noyau.
U_BOOT_TIMEOUT="20"
U_BOOT_ROOT="root=PARTUUID=$DISQUE_ID-02"
U_BOOT_PARAMETERS="rootfstype=ext4 rootwait fsck.repair=yes console=$OPI_CONSOLE console=tty1"
U_BOOT_FDT_DIR="/usr/lib/linux-image-"
U_BOOT_FDT="$OPI_DTB"
CFG
  # --force-confold : garder nos réglages quand un paquet apporte les siens, sans question.
  dans "$r" apt-get -q update
  dans "$r" apt-get -q -y -o Dpkg::Options::=--force-confold install --no-install-recommends "$NOYAU_PAQUET" u-boot-menu
  dans "$r" u-boot-update
  grep -q "^[[:space:]]*fdt .*$OPI_DTB" "$r/boot/extlinux/extlinux.conf" \
    || mourir "$OPI_DTB absent du noyau ou d'extlinux.conf : cette carte n'est pas gérée"
  # Preuve prise sur le noyau installé, pas dans une documentation : chaque pilote existe.
  k="$(cd "$r/lib/modules" && echo *)"
  for m in $OPI_MODULES; do
    dans "$r" modinfo -k "$k" -n "$m" >/dev/null || mourir "pilote $m absent du noyau $k : la carte n'est pas gérée"
  done
  uboot_construire "$r"
}

amorcage_brut() { dd if="$TRAVAIL/uboot.bin" of="$1" bs=1024 seek="$UBOOT_KIO" conv=notrunc status=none; }

amorcage_versions() {
  echo "u-boot=$UBOOT_COMMIT $UBOOT_DEFCONFIG"
  echo "tf-a=$TFA_COMMIT $TFA_PLAT"
}

# shellcheck shell=bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Amorçage commun aux Orange Pi : noyau Debian (linux-image-arm64), menu extlinux tenu à jour par
# u-boot-menu, U-Boot compilé depuis ses sources et écrit au début du disque, hors des partitions.
# Lu par orange-pi-zero3.sh et orange-pi-5.sh, qui donnent CARTE_NOM, OPI_DTB, OPI_CONSOLE,
# OPI_MODULES (pilotes sans lesquels la carte ne sert à rien), UBOOT_DEFCONFIG, UBOOT_BIN,
# UBOOT_KIO, TFA_PLAT, TFA_BL31.

# Commits précis (THIRD_PARTY.md § 5). À relever ensemble, puis réessayer sur une vraie carte.
UBOOT_DEPOT=https://github.com/u-boot/u-boot.git
UBOOT_COMMIT=5508406582f6f7120dce0c4b3059819a41788db2   # v2026.10
TFA_DEPOT=https://github.com/ARM-software/arm-trusted-firmware.git
TFA_COMMIT=16868ce4eafdbf7903fcd7eb15429d4e8b258de4     # lts-v2.14.9
RKBIN_DEPOT=https://github.com/rockchip-linux/rkbin.git
RKBIN_COMMIT=3e288fe814e059dd06833495f845cab04ac20a5c   # pas d'étiquette
RKBIN_DDR=bin/rk35/rk3588_ddr_lp4_2112MHz_lp5_2400MHz_v1.24.bin
NOYAU_PAQUET="${NOYAU_PAQUET:-linux-image-arm64}"

recuperer() { # <dépôt> <commit> <dossier> : ce commit et rien d'autre
  git init -q "$3"
  git -C "$3" fetch -q --depth 1 "$1" "$2"
  git -C "$3" -c advice.detachedHead=false checkout -q FETCH_HEAD
  [ "$(git -C "$3" rev-parse HEAD)" = "$2" ] || mourir "commit inattendu : $1"
}

uboot_construire() {
  local w="$TRAVAIL/uboot" cc="" args=()
  [ "$(uname -m)" = aarch64 ] || cc=aarch64-linux-gnu-
  dire "TF-A ($TFA_PLAT) et U-Boot ($UBOOT_DEFCONFIG)"
  recuperer "$TFA_DEPOT" "$TFA_COMMIT" "$w/tfa"
  recuperer "$UBOOT_DEPOT" "$UBOOT_COMMIT" "$w/u-boot"
  make -s -C "$w/tfa" CROSS_COMPILE="$cc" PLAT="$TFA_PLAT" DEBUG=0 -j"$(nproc)" bl31
  args=(BL31="$w/tfa/build/$TFA_PLAT/release/$TFA_BL31")
  if [ "$TFA_PLAT" = rk3588 ]; then
    recuperer "$RKBIN_DEPOT" "$RKBIN_COMMIT" "$w/rkbin"
    args+=(ROCKCHIP_TPL="$w/rkbin/$RKBIN_DDR")
    install -D -m 0644 "$w/rkbin/LICENSE" "$1/usr/share/doc/rtkc-station-image/rkbin-LICENSE"
  else
    args+=(SCP=/dev/null)   # pas de programme pour le petit processeur de veille
  fi
  make -s -C "$w/u-boot" CROSS_COMPILE="$cc" "$UBOOT_DEFCONFIG"
  make -s -C "$w/u-boot" CROSS_COMPILE="$cc" "${args[@]}" -j"$(nproc)"
  install -m 0644 "$w/tfa/docs/license.rst" "$1/usr/share/doc/rtkc-station-image/tf-a-license.rst"
  install -m 0644 "$w/u-boot/Licenses/gpl-2.0.txt" "$1/usr/share/doc/rtkc-station-image/u-boot-gpl-2.0.txt"
  mv "$w/u-boot/$UBOOT_BIN" "$TRAVAIL/uboot.bin"
  rm -rf "$w"
  [ $(( UBOOT_KIO * 1024 + $(stat -c %s "$TRAVAIL/uboot.bin") )) -lt $((16 * 1024 * 1024)) ] || mourir "U-Boot trop gros"
}

amorcage_installer() {
  local r="$1" k m
  dire "Amorçage $CARTE_NOM : noyau Debian, $OPI_DTB"
  cat > "$r/etc/default/u-boot" <<CFG
# RTKC Station, $CARTE_NOM : lu par u-boot-update, qui réécrit /boot/extlinux/extlinux.conf à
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
    dans "$r" modinfo -k "$k" -n "$m" >/dev/null || mourir "pilote $m absent du noyau $k : $CARTE_NOM n'est pas gérée"
  done
  uboot_construire "$r"
}

amorcage_brut() { dd if="$TRAVAIL/uboot.bin" of="$1" bs=1024 seek="$UBOOT_KIO" conv=notrunc status=none; }

amorcage_versions() {
  echo "u-boot=$UBOOT_COMMIT $UBOOT_DEFCONFIG"
  echo "tf-a=$TFA_COMMIT $TFA_PLAT"
  if [ "$TFA_PLAT" = rk3588 ]; then echo "rkbin=$RKBIN_COMMIT $RKBIN_DDR"; fi
}

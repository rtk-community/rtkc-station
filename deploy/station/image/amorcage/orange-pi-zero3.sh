# shellcheck shell=bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# shellcheck disable=SC2034  # variables lues par orange-pi.sh
# Orange Pi Zero 3 (Allwinner H618) : tout l'amorçage est libre. La puce lit U-Boot à 8 Kio.
CARTE_NOM="Orange Pi Zero 3"
OPI_DTB=allwinner/sun50i-h618-orangepi-zero3.dtb
OPI_CONSOLE=ttyS0,115200
# Carte microSD, alimentation (AXP313), Ethernet (contrôleur puis puce YT8531), USB.
OPI_MODULES="sunxi_mmc axp20x_i2c axp20x_regulator i2c_mv64xxx dwmac_sun8i motorcomm phy_sun4i_usb ehci_platform ohci_platform"
UBOOT_DEFCONFIG=orangepi_zero3_defconfig
UBOOT_BIN=u-boot-sunxi-with-spl.bin
UBOOT_KIO=8
TFA_PLAT=sun50i_h616
TFA_BL31=bl31.bin
# shellcheck source=deploy/station/image/amorcage/orange-pi.sh
. "$ICI/amorcage/orange-pi.sh"

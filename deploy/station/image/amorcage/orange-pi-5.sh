# shellcheck shell=bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# shellcheck disable=SC2034  # variables lues par orange-pi.sh
# Orange Pi 5 (Rockchip RK3588S). La puce lit U-Boot à 32 Kio. La mise en route de la mémoire est un
# programme de Rockchip sans sources (rkbin, redistribuable, THIRD_PARTY.md § 5) : il n'y a pas de
# remplaçant libre.
CARTE_NOM="Orange Pi 5"
OPI_DTB=rockchip/rk3588s-orangepi-5.dtb
OPI_CONSOLE=ttyS2,1500000
# Carte microSD, alimentation (RK806), Ethernet (contrôleur puis puce YT8531), USB 2 et 3.
OPI_MODULES="dw_mmc_rockchip rk8xx_spi rk808_regulator spi_rockchip dwmac_rk motorcomm phy_rockchip_inno_usb2 phy_rockchip_naneng_combphy phy_rockchip_usbdp dwc3 ehci_platform ohci_platform"
UBOOT_DEFCONFIG=orangepi-5-rk3588s_defconfig
UBOOT_BIN=u-boot-rockchip.bin
UBOOT_KIO=32
TFA_PLAT=rk3588
TFA_BL31=bl31/bl31.elf
# shellcheck source=deploy/station/image/amorcage/orange-pi.sh
. "$ICI/amorcage/orange-pi.sh"

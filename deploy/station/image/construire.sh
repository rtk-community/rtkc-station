#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# RTKC Station : image système prête à copier sur carte microSD, Station déjà installée.
#
#   sudo construire.sh <carte> <dossier de sortie> --paquet <rtkc-station-c-<version>-aarch64-….tar.gz>
#                      [--sans-signature]
#
# Cartes : raspberry-pi (3B, 3B+, 4 et 5, une seule image), orange-pi-zero3, orange-pi-5.
# Le système est le même partout (Debian 13, Station, réglages : commun.sh) ; seul ce qui fait
# démarrer la carte diffère (amorcage/<carte>.sh).
#
# --paquet : archive d'une version publiée, avec SHA256SUMS et SHA256SUMS.sig à côté ; la signature
# est vérifiée avec la clé du dépôt (install.sh --verifier). --sans-signature : paquet construit
# sur place, sans vérification ; le nom de l'image et sa fiche portent alors « non-signe ».
#
# Produit rtkc-station-<version>-<carte>-<AAAAMMJJ>.img.xz et son .sha256, après contrôle
# (verifier-image.sh). Fiche : docs/images.md. Outils : voir .github/workflows/images.yml.
set -euo pipefail

ICI="$(cd "$(dirname "$0")" && pwd)"
DEPOT="$(cd "$ICI/../../.." && pwd)"
# shellcheck source=deploy/station/image/commun.sh
. "$ICI/commun.sh"

CARTE="${1:?carte : raspberry-pi, orange-pi-zero3 ou orange-pi-5}"
SORTIE="${2:?dossier de sortie}"
shift 2
PAQUET=""; SIGNE=1
while [ $# -gt 0 ]; do
  case "$1" in
    --paquet) PAQUET="$(readlink -f "${2:?}")"; shift ;;
    --sans-signature) SIGNE=0 ;;
    *) mourir "option inconnue : $1" ;;
  esac
  shift
done
case "$CARTE" in raspberry-pi|orange-pi-zero3|orange-pi-5) ;; *) mourir "carte inconnue : $CARTE" ;; esac
[ "$(id -u)" = 0 ] || mourir "à lancer en root (chroot, montages)"
[[ "$(basename "$PAQUET")" =~ ^rtkc-station-c-([0-9A-Za-z.-]+)-aarch64-unknown-linux-musl\.tar\.gz$ ]] \
  || mourir "--paquet : rtkc-station-c-<version>-aarch64-unknown-linux-musl.tar.gz attendu"
VERSION="${BASH_REMATCH[1]}"
if [ "$SIGNE" = 1 ]; then
  bash "$DEPOT/deploy/station/install.sh" --verifier "$PAQUET" || mourir "paquet refusé"
else
  VERSION="$VERSION-non-signe"
fi

mkdir -p "$SORTIE"; SORTIE="$(cd "$SORTIE" && pwd)"
TRAVAIL="$SORTIE/.travail"
R="$TRAVAIL/racine"
[ ! -e "$TRAVAIL" ] || mourir "$TRAVAIL existe déjà (construction en cours ou interrompue) : vérifiez que rien n'y est monté, puis effacez-le"
mkdir -p "$TRAVAIL"
trap 'demonter_chroot "$R"' EXIT
# Identifiant du disque, tiré pour cette image : la racine se retrouve par PARTUUID.
DISQUE_ID="$(od -An -N4 -tx4 /dev/urandom | tr -d ' \n')"

systeme_de_base "$R"
monter_chroot "$R"
installer_station "$R" "$PAQUET" "$DEPOT/deploy/station/install.sh"
reglages "$R" "$ICI"
printf 'LABEL=rtkc-racine\t/\text4\tdefaults,noatime\t0\t1\nLABEL=RTKC-BOOT\t/boot/firmware\tvfat\tdefaults,noatime,umask=0022,nofail\t0\t2\n' > "$R/etc/fstab"

# shellcheck source=/dev/null
. "$ICI/amorcage/$CARTE.sh"
amorcage_installer "$R"
{
  echo "RTKC Station, image système"
  echo "carte=$CARTE"
  echo "station=$VERSION"
  echo "date=$(date -u +%Y-%m-%d)"
  echo "debian=$DEBIAN_SUITE $(cat "$R/etc/debian_version")"
  echo "commit=$(git -C "$DEPOT" rev-parse HEAD 2>/dev/null || echo inconnu)"
  echo "noyaux=$(cd "$R/lib/modules" && echo *)"
  amorcage_versions "$R"
} > "$R/etc/rtkc-image"
nettoyer "$R"
demonter_chroot "$R"

# Disque : table MBR ; 16 Mio libres au début (U-Boot des Orange Pi) ; partition 1 FAT32
# « RTKC-BOOT » de 512 Mio, lisible depuis n'importe quel ordinateur (/boot/firmware) ; partition 2
# ext4 « rtkc-racine », agrandie à toute la carte au premier démarrage.
IMG="$SORTIE/rtkc-station-$VERSION-$CARTE-$(date -u +%Y%m%d).img"
dire "Assemblage : $IMG"
mkfs.vfat -F 32 -n RTKC-BOOT -C "$TRAVAIL/boot.vfat" $((512 * 1024)) >/dev/null
mcopy -s -p -m -i "$TRAVAIL/boot.vfat" "$R/boot/firmware/"* ::/
rm -rf "${R:?}/boot/firmware/"*
MO=$(( $(du -sxm "$R" | cut -f1) * 12 / 10 + 300 ))
# Deux fonctions récentes d'ext4 en moins : la lecture par U-Boot reste sûre.
mkfs.ext4 -q -O ^metadata_csum_seed,^orphan_file -L rtkc-racine -d "$R" -E root_owner=0:0 "$TRAVAIL/racine.ext4" "${MO}M"
rm -f "$IMG"
truncate -s $(( (528 + MO + 1) * 1024 * 1024 )) "$IMG"
sfdisk -q "$IMG" <<EOF
label: dos
label-id: 0x$DISQUE_ID
start=16MiB, size=512MiB, type=c
start=528MiB, size=${MO}MiB, type=83, bootable
EOF
dd if="$TRAVAIL/boot.vfat" of="$IMG" bs=1M seek=16 conv=notrunc,sparse status=none
dd if="$TRAVAIL/racine.ext4" of="$IMG" bs=1M seek=528 conv=notrunc,sparse status=none
amorcage_brut "$IMG"
rm -rf "$TRAVAIL"

bash "$ICI/verifier-image.sh" --image "$IMG" --carte "$CARTE"
dire "Compression"
xz -T0 -6 --keep "$IMG"          # le .img reste, pour essai-demarrage.sh
cd "$SORTIE"
sha256sum "$(basename "$IMG").xz" | tee "$(basename "$IMG").xz.sha256"

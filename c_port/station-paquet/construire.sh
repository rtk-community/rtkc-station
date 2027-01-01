#!/usr/bin/env bash
# Paquet de la Station C (port C23, c_port/station*) pour une Station en service : un seul
# programme, rtkc-station (une seule Station, AGENTS.md § 1), et les fichiers d'installation
# de deploy/station et l'outil du pare-feu, sauf mettre-a-jour.sh, propre au paquet C (c_port/station-paquet/
# mettre-a-jour.sh : passage d'une Station ou d'une ancienne Master au programme unique,
# configuration contrôlée par le nouveau programme avant tout changement, programme, lanceur,
# service et provenance d'avant gardés, retour-arriere.sh). rtkc-station-master est une copie
# du même programme (fichier ordinaire, même empreinte) : les anciennes Master acceptent ainsi
# l'archive par l'envoi manuel ou par le hub (elles y cherchent ce nom) ; le programme lit
# l'édition d'origine au démarrage (docs/exploitation/station-unique.md).
#
#   c_port/station-paquet/construire.sh <aarch64|armv7|x86_64> <dossier de sortie> [version]
#
# Le programme porte le numéro de c_port/station/VERSION (ST_VERSION de station/station.mk). La
# version du paquet est ce numéro par défaut ; une version donnée de la forme X.Y.Z (paquet publié)
# ou X.Y.Z-rc.N (version candidate, N entier à partir de 1) doit porter ce numéro. Le programme
# d'une version candidate annonce « X.Y.Z-rc.N », comme son paquet (--version, /api/status,
# annonces au hub, rapports) : la mise à jour signée la classe avant X.Y.Z et avant la candidate
# suivante, rc.9 avant rc.10 (SemVer, c_port/station-majour/src/st_update.c). La forme collée
# « X.Y.Z-rcN » est refusée : SemVer la compare comme un texte (« rc10 » avant « rc2 »). Toute
# autre forme (« dev », « 1.0.0-essai ») ne nomme qu'un paquet d'essai, dont le programme annonce
# le numéro de VERSION.
# Publication : docs/publication.md (flux .github/workflows/publication.yml).
#
# Produit <sortie>/rtkc-station-c-<version>-<cible>.tar.gz (cible : aarch64-unknown-linux-musl,
# armv7-unknown-linux-musleabihf ou x86_64-unknown-linux-musl, les noms que lit
# deploy/station/install.sh). armv7 : Raspberry Pi 32 bits et routeurs ARM 32 bits ; les entiers de
# 128 bits de la lecture TOML sont portables depuis le 16/12/2026 (include/station/st_u128.h, sans
# __int128).
# Depuis la sortie du Rust (étape 2, c_port/docs/station-sortie-du-rust.md), c'est le seul paquet
# publié de la Station ; il contient : programmes
# statiques (musl), sans bibliothèque à installer sur la machine. Compilation croisée par
# clang 18 (-std=c23 -Wall -Wextra -Wpedantic -Werror, comme `make normes`) contre une racine
# Alpine 3.22 de l'architecture visée (musl, libevent, OpenSSL, zlib, Jansson en .a), posée par
# apk dans un conteneur Alpine épinglé par son empreinte : aucun programme de l'architecture
# visée n'est exécuté pendant la construction. Les versions des paquets Alpine utilisés sont
# écrites dans CONSTRUCTION, avec le commit. Les licences des bibliothèques
# liées et du code réécrit d'après un autre projet sont dans licences/ : la construction s'arrête si une version posée par apk n'est pas
# celle du texte gardé dans le dépôt, ou si un texte manque (tools/licences_paquet.py).
#
# Prérequis : docker, clang-18, ld.lld (lld-18), llvm-strip-18, python3, make, sha256sum, strings, et les
# en-têtes de zlib et d'OpenSSL de la machine qui construit (zlib1g-dev, libssl-dev) : l'outil qui
# compresse les pages (station-reseau/tools/compacter.c) tourne sur elle.
# Variables : ALPINE_IMAGE, ALPINE_MIROIR, RACINE (racine Alpine déjà posée, réutilisée),
# CONSTRUCTION_DIR (dossier de compilation), CONSTRUIRE_CONTROLE_SEUL=1 (contrôle de la version
# seulement, rien n'est construit).
set -euo pipefail

ICI="$(cd "$(dirname "$0")" && pwd)"
DEPOT="$(cd "$ICI/../.." && pwd)"
NUMERO="$(tr -d '[:space:]' < "$DEPOT/c_port/station/VERSION")"
ARCH="${1:?aarch64, armv7 ou x86_64}"; OUT="${2:?dossier de sortie}"; VERSION="${3:-$NUMERO}"
# Triplet Alpine (racine, compilateur) et cible publiée (nom du paquet, comme les anciens paquets Rust).
case "$ARCH" in
  aarch64|x86_64) TRIPLE="$ARCH-alpine-linux-musl"; TARGET="$ARCH-unknown-linux-musl" ;;
  armv7) TRIPLE="armv7-alpine-linux-musleabihf"; TARGET="armv7-unknown-linux-musleabihf" ;;
  *) echo "architecture : aarch64, armv7 ou x86_64" >&2; exit 2 ;;
esac
case "$VERSION" in ''|*[!0-9A-Za-z._+-]*) echo "version invalide : $VERSION" >&2; exit 2 ;; esac
case "$NUMERO" in ''|*[!0-9.]*) echo "c_port/station/VERSION invalide : $NUMERO" >&2; exit 2 ;; esac
# Paquet publié (X.Y.Z) ou version candidate (X.Y.Z-rc.N) : même numéro que c_port/station/VERSION,
# sinon le programme dirait une autre version que son paquet. ANNONCE : ce que dit le programme.
ANNONCE="$NUMERO"
case "$VERSION" in
  "$NUMERO") ANNONCE="$VERSION" ;;
  *)
    if printf '%s\n' "$VERSION" | grep -Eqx '[0-9]+\.[0-9]+\.[0-9]+(-rc\.?[0-9]*(\.[0-9]+)*)?'; then
      # Forme d'une version publiée ou candidate : elle doit être exacte.
      if [ "${VERSION%%-rc*}" != "$NUMERO" ]; then
        echo "version $VERSION différente de c_port/station/VERSION ($NUMERO) : relever d'abord le numéro" >&2
        echo "(c_port/station/VERSION, par une modification relue : docs/publication.md)" >&2
        exit 2
      fi
      if ! printf '%s\n' "$VERSION" | grep -Eqx '[0-9]+\.[0-9]+\.[0-9]+-rc\.[1-9][0-9]*'; then
        echo "version candidate $VERSION refusée : « X.Y.Z-rc.N » attendu, N entier à partir de 1, sans zéro devant (la forme collée « rcN » classerait mal les candidates à la mise à jour signée)" >&2
        exit 2
      fi
      ANNONCE="$VERSION"
    fi ;;
esac
# Contrôle seul (essai de tools/version_publication.py) : dit ce que le programme annoncerait,
# sans rien construire.
if [ "${CONSTRUIRE_CONTROLE_SEUL:-0}" = 1 ]; then echo "annonce=$ANNONCE"; exit 0; fi
IMAGE="${ALPINE_IMAGE:-alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f}"
MIROIR="${ALPINE_MIROIR:-https://dl-cdn.alpinelinux.org/alpine/v3.22/main}"
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
TRAVAIL="${CONSTRUCTION_DIR:-$OUT/.construction-$ARCH}"
RACINE="${RACINE:-$TRAVAIL/racine}"
# Jansson : pour les sources du levé partagées avec le hub (c_port/leve). Il n'est lié que si elles sont là
# (station-reseau/reseau.mk) ; le reste de la Station garde st_json.h.
PAQUETS="musl-dev gcc libevent-dev libevent-static openssl-dev openssl-libs-static zlib-dev zlib-static jansson-dev jansson-static linux-headers"

for outil in docker clang-18 ld.lld llvm-strip-18 readelf python3 make sha256sum strings; do
  command -v "$outil" >/dev/null || { echo "outil absent : $outil" >&2; exit 1; }
done
clang-18 -x c -fsyntax-only - >/dev/null <<'C' || { echo "en-têtes absents : installer zlib1g-dev et libssl-dev" >&2; exit 1; }
#include <zlib.h>
#include <openssl/evp.h>
C

# 1. Racine Alpine de l'architecture visée (apk --arch, sans exécuter de programme visé).
if [ ! -f "$RACINE/usr/lib/libevent_core.a" ]; then
  mkdir -p "$RACINE"
  CA=()
  # Proxy à réécriture TLS (poste d'essai) : son AC, si elle est donnée.
  [ -n "${SSL_CERT_FILE:-}" ] && [ -f "$SSL_CERT_FILE" ] && CA=(-v "$SSL_CERT_FILE:/etc/ssl/certs/ca-certificates.crt:ro")
  docker run --rm "${CA[@]}" -v "$RACINE:/racine" "$IMAGE" sh -euc "
    apk --arch $ARCH --root /racine --initdb --keys-dir /usr/share/apk/keys/$ARCH -X $MIROIR \
        --no-scripts --no-cache add $PAQUETS >/dev/null
    apk --arch $ARCH --root /racine --keys-dir /usr/share/apk/keys/$ARCH info -v 2>/dev/null | sort > /racine/.paquets
    chown -R $(id -u):$(id -g) /racine"
fi
# Avant de compiler : les licences du dépôt sont celles des versions posées.
python3 -I "$DEPOT/tools/licences_paquet.py" racine "$RACINE/.paquets" >&2

# 2. Compilation (cibles de c_port/Makefile, dossier propre).
B="$TRAVAIL/build"
CC="clang-18 --target=$TRIPLE --sysroot=$RACINE"
# Options du programme livré. Les outils de construction tournent sur l'hôte.
PROTECTION="-fstack-protector-strong -ftrivial-auto-var-init=zero -fPIE"
case "$ARCH" in
  x86_64) PROTECTION+=" -fstack-clash-protection -fcf-protection=full" ;;
  aarch64) PROTECTION+=" -fstack-clash-protection -mbranch-protection=standard" ;;
  armv7) ;; # clang 18 ne propose pas ces deux options sur ARM 32 bits.
esac
LIEN="-fuse-ld=lld -Wl,-z,relro,-z,now,-z,noexecstack"
# Les bibliothèques statiques viennent de la racine Alpine, sans recompilation.
# Les en-têtes fortify supplémentaires de musl ne font pas partie de cette racine.
make -s -C "$DEPOT/c_port" -j"$(nproc)" BUILD="$B" CC="$CC" CC_HOTE=clang-18 EXTRA_CFLAGS="$PROTECTION" LDFLAGS="-static-pie $LIEN" ST_VERSION="$ANNONCE" \
  "$B/rtkc-station"

# 3. Paquet : programmes C + fichiers d'installation de deploy/station (inchangés).
D="rtkc-station-c-$VERSION-$TARGET"
rm -rf "${OUT:?}/$D"
mkdir -p "$OUT/$D"
llvm-strip-18 --keep-symbol=__stack_chk_fail -o "$OUT/$D/rtkc-station" "$B/rtkc-station"
chmod 0755 "$OUT/$D/rtkc-station"
file "$OUT/$D/rtkc-station" | grep -Eq 'statically linked|static-pie linked' || { echo "rtkc-station : binaire non statique" >&2; exit 1; }
python3 -I "$DEPOT/tools/verifier_paquet_elf.py" "$OUT/$D/rtkc-station"
cp -- "$OUT/$D/rtkc-station" "$OUT/$D/rtkc-station-master"
cmp -s "$OUT/$D/rtkc-station" "$OUT/$D/rtkc-station-master" || { echo "copie Master différente" >&2; exit 1; }
cp "$DEPOT/deploy/station/install.sh" "$DEPOT/deploy/station/rtkc-station.service" \
   "$DEPOT/deploy/station/station-launcher.sh" "$ICI/mettre-a-jour.sh" "$DEPOT/deploy/station/rtkc-pride" \
   "$DEPOT/deploy/station/station.example.toml" "$DEPOT/deploy/pare-feu/rtkc-pare-feu" \
   "$DEPOT/LICENSE" "$OUT/$D/"
mkdir "$OUT/$D/licences"
cp "$ICI/licences"/* "$OUT/$D/licences/"
COMMIT="$(git -C "$DEPOT" rev-parse HEAD 2>/dev/null || echo inconnu)"
{
  echo "Station de RTK Community, port C23 (c_port/station*), programme unique"
  echo "version : $ANNONCE (paquet $VERSION)"
  echo "commit : $COMMIT"
  echo "construit le : $(date -u '+%Y-%m-%d %H:%M UTC')"
  echo "cible : $TARGET (statique, musl)"
  echo "compilateur : $(clang-18 --version | head -n1) ; -std=c23 -Wall -Wextra -Wpedantic -Werror -O2 -ffp-contract=off $PROTECTION"
  echo "édition de liens : -static-pie $LIEN"
  echo "racine : $IMAGE, miroir $MIROIR"
  echo "paquets Alpine :"
  sed 's/^/  /' "$RACINE/.paquets" 2>/dev/null || true
  # Liste de la page « À propos » telle qu'elle est dans le programme (bibliothèques C liées).
  libs="$( { strings -n 8 "$OUT/$D/rtkc-station" || true; } | grep -m1 '^\[\["' || true)"
  echo "bibliothèques liées (page « À propos ») : ${libs:-introuvable}"
  echo "empreintes :"
  (cd "$OUT/$D" && sha256sum rtkc-station rtkc-station-master | sed 's/^/  /')
} > "$OUT/$D/CONSTRUCTION"
python3 -I "$DEPOT/tools/licences_paquet.py" paquet "$OUT/$D" >&2
tar -C "$OUT" --owner=0 --group=0 --numeric-owner -czf "$OUT/$D.tar.gz" "$D"
rm -rf "${OUT:?}/$D"
echo "$OUT/$D.tar.gz"

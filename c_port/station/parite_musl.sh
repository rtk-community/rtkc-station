#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Parité au bit près de la Station C des paquets (statique, musl) contre l'oracle Rust construit
# pour la même bibliothèque C (x86_64-unknown-linux-musl). Choix et mesures :
# c_port/docs/station-calculs-musl.md.
#
#   c_port/station/parite_musl.sh <dossier de travail> <racine Alpine x86_64> [racine aarch64] [racine armv7]
#   (make test-station-musl MUSL_RACINE_X86_64=… MUSL_RACINE_AARCH64=… ARMV7_RACINE=…)
#
# Les racines sont celles de station-paquet/construire.sh (RACINE). Le corpus du socle n'est jamais
# écrit sur le disque (plus d'un Go) : la sortie de l'oracle est lue une seule fois et donnée en même
# temps au programme d'essai de chaque architecture (x86_64 en natif, aarch64 sous qemu-aarch64,
# armv7 sous qemu-arm) ; son empreinte SHA-256 et son nombre de lignes sont écrits dans le compte
# rendu.
#
# Critère, sans tolérance : x86_64 et aarch64 : 0 écart ; armv7 : écarts seulement sur les cas où
# l'oracle 64 bits donne un nombre de cœurs ou de récepteurs au-delà de 2^32 − 1 (écart
# d'architecture déclaré : entrée refusée par h_base.c), comptés à part dans le flux, ligne par
# ligne : même ensemble de lignes exigé.
set -euo pipefail
T="${1:?dossier de travail}"; RX="${2:?racine Alpine x86_64}"; RA="${3:-}"; R7="${4:-}"
ICI="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$T"; T="$(cd "$T" && pwd)"
# Cible Cargo : celle des oracles de la Station (ST16CARGO, sous-dossier de la cible musl) si donnée.
CIBLE="${CARGO_TARGET_DIR:-$T/cargo}"
RUSTV="$(sed -n 's/^channel = "\([0-9.]*\)"$/\1/p' "$ICI/../rust-toolchain.toml")"
[ -n "$RUSTV" ] || { echo "version de Rust de la Station illisible"; exit 2; }
for o in clang-18 cargo llvm-ar-18 python3; do command -v "$o" >/dev/null || { echo "outil absent : $o"; exit 2; }; done
rustup +"$RUSTV" target list --installed 2>/dev/null | grep -qx x86_64-unknown-linux-musl || {
  echo "cible Rust absente : rustup target add --toolchain $RUSTV x86_64-unknown-linux-musl"; exit 2; }

# 1. Oracle Rust pour musl (ring compile son C avec clang contre la racine Alpine).
echo "== oracle-station pour x86_64-unknown-linux-musl (Rust $RUSTV)"
( cd "$ICI/oracle-station" && \
  CC_x86_64_unknown_linux_musl="clang-18 --target=x86_64-alpine-linux-musl --sysroot=$RX" \
  AR_x86_64_unknown_linux_musl=llvm-ar-18 CARGO_TARGET_DIR="$CIBLE" RUSTUP_TOOLCHAIN="$RUSTV" \
  cargo build --release --offline --locked --target x86_64-unknown-linux-musl )
ORACLE="$CIBLE/x86_64-unknown-linux-musl/release/station-oracle"
file "$ORACLE" | grep -q 'static' || { echo "oracle non statique : $ORACLE"; exit 1; }

# 2. Programme d'essai du socle pour chaque architecture (statique, musl, clang 18, -Werror).
declare -A LANCE=([x86_64]="" [aarch64]="qemu-aarch64" [armv7]="qemu-arm")
declare -A TRIPLE=([x86_64]=x86_64-alpine-linux-musl [aarch64]=aarch64-alpine-linux-musl [armv7]=armv7-alpine-linux-musleabihf)
declare -A RAC=([x86_64]="$RX" [aarch64]="$RA" [armv7]="$R7")
source "$ICI/station-paquet/options-musl.sh"
ARCHS=()
for a in x86_64 aarch64 armv7; do
  [ -n "${RAC[$a]}" ] || continue
  [ -z "${LANCE[$a]}" ] || command -v "${LANCE[$a]}" >/dev/null || { echo "${LANCE[$a]} absent"; exit 2; }
  options_musl "$a"
  echo "== test_station pour $a ($PROTECTION)"
  make -s -C "$ICI" -j"$(nproc)" BUILD="$T/$a" CC="clang-18 --target=${TRIPLE[$a]} --sysroot=${RAC[$a]}" \
    CC_HOTE=clang-18 EXTRA_CFLAGS="$PROTECTION" LDFLAGS="-static-pie $LIEN" "$T/$a/test_station"
  ARCHS+=("$a")
done

# 3. Un seul passage de l'oracle, donné à chaque programme d'essai par des tubes nommés.
rm -f "$T"/tube-* "$T"/res-* "$T"/ecarts-*
CONSO=()
for a in "${ARCHS[@]}"; do
  mkfifo "$T/tube-$a"
  # armv7 : -v, chaque écart est écrit (numéro de ligne), pour le comparer à l'ensemble déclaré.
  v=; [ "$a" = armv7 ] && v=-v
  ${LANCE[$a]} "$T/$a/test_station" $v "$T/tube-$a" > "$T/res-$a.txt" 2> "$T/ecarts-$a.txt" &
  CONSO+=($!)
done
mkfifo "$T/tube-sha" "$T/tube-cap"
sha256sum < "$T/tube-sha" > "$T/res-sha256.txt" &
CONSO+=($!)
# Lignes du corpus (numérotées comme le programme d'essai) dont les cœurs ou les récepteurs
# dépassent 2^32 − 1 : jetons 3 et 7 de l'entrée de st_capacity_evaluate et st_capacity_current.
awk -F '\t' '{ if ($1 == "st_capacity_evaluate" || $1 == "st_capacity_current") { split($2, t, " ");
  if (length(t[3]) > 10 || (length(t[3]) == 10 && t[3] > "4294967295") || length(t[7]) > 10 || (length(t[7]) == 10 && t[7] > "4294967295")) print $1, NR } }' \
  < "$T/tube-cap" > "$T/res-declares.txt" &
CONSO+=($!)
DEST=()
for a in "${ARCHS[@]}"; do DEST+=("$T/tube-$a"); done
echo "== oracle -> ${ARCHS[*]} (un passage)"
"$ORACLE" | tee "${DEST[@]}" "$T/tube-sha" > "$T/tube-cap"
codes=()
for p in "${CONSO[@]}"; do if wait "$p"; then codes+=(0); else codes+=($?); fi; done
rm -f "$T"/tube-*

# 4. Compte rendu et critère.
echo "corpus (oracle musl) : $(cut -d' ' -f1 "$T/res-sha256.txt")"
echo "cas déclarés (cœurs ou récepteurs > 2^32 − 1) : $(wc -l < "$T/res-declares.txt")"
e=0; i=0
for a in "${ARCHS[@]}"; do
  echo "---- $a : code ${codes[$i]}"; i=$((i+1))
  grep -E '^parité|^RÉSULTAT' "$T/res-$a.txt" || true
  awk 'NR > 1 && $3 > 0 && $1 !~ /^parit|^RÉSULTAT/' "$T/res-$a.txt" || true
  sed -n 's/^ÉCART \([^ ]*\) (ligne \([0-9]*\)).*/\1 \2/p' "$T/ecarts-$a.txt" | sort > "$T/ecarts-$a.lignes"
  if [ "$a" = armv7 ]; then
    if cmp -s "$T/ecarts-$a.lignes" <(sort "$T/res-declares.txt"); then
      echo "armv7 : $(wc -l < "$T/ecarts-$a.lignes") écarts, tous et seulement les cas déclarés"
    else
      echo "ÉCHEC armv7 : écarts différents des cas déclarés"; diff <(sort "$T/res-declares.txt") "$T/ecarts-$a.lignes" | head -20; e=1
    fi
    grep -q 'contrôles propres au C : [0-9]*, 0 échecs' "$T/res-$a.txt" || { echo "ÉCHEC armv7 : contrôles C"; e=1; }
  else
    grep -q '^RÉSULTAT : IDENTIQUE' "$T/res-$a.txt" || { echo "ÉCHEC $a"; head -c 3000 "$T/ecarts-$a.txt"; e=1; }
  fi
done
[ "$e" = 0 ] && echo "RÉSULTAT : PARITÉ MUSL VÉRIFIÉE (${ARCHS[*]})" || echo "RÉSULTAT : ÉCHEC"
exit "$e"

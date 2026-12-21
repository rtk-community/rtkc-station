#!/usr/bin/env bash
# Banc de bascule Station Rust → Station C → retour Station Rust, dans un conteneur Debian 13
# (faux dossier racine : jamais le /usr/local ni le systemd de la machine qui lance le banc).
# Le conteneur a son propre réseau (aucun port de la machine n'est pris, rien ne sort : faux
# récepteurs et faux caster tournent dedans, sur 127.0.0.1).
#
# PÉRIMÉ (20/12/2026) : procédure remplacée par la voie A pour le poste d’essai (docs/exploitation/voie-a-54.md,
# banc/voie-a.sh) ; son étape 3 lance mettre-a-jour.sh sans --vers-programme-unique (refusé, code 2).
#
#   c_port/station-paquet/banc/bascule.sh <dossier des paquets> <programme Rust Master x86_64> <faux_recepteur>
#
# <dossier des paquets> : sortie de construire.sh pour aarch64 et x86_64, avec SHA256SUMS.
# <programme Rust Master> : rtkc-station-master construit depuis le même commit
#   (cargo build --release --locked -p rtkc-station).
# <faux_recepteur> : banc/faux_recepteur.c compilé (voir essai-station.sh).
set -euo pipefail
ICI="$(cd "$(dirname "$0")" && pwd)"
DEPOT="$(cd "$ICI/../../.." && pwd)"
P="$(cd "${1:?paquets}" && pwd)"; RUST="$(readlink -f "${2:?programme Rust}")"; FR="$(readlink -f "${3:?faux_recepteur}")"
IMAGE="${DEBIAN_IMAGE:-debian:trixie-slim}"
CA=()
[ -n "${SSL_CERT_FILE:-}" ] && [ -f "$SSL_CERT_FILE" ] && CA=(-v "$SSL_CERT_FILE:/etc/ssl/ac-proxy.crt:ro")
exec docker run --rm "${CA[@]}" \
  -v "$ICI:/banc:ro" -v "$P:/entrees/paquets:ro" -v "$RUST:/entrees/rust/rtkc-station-master:ro" \
  -v "$FR:/entrees/faux_recepteur:ro" -v "$DEPOT/deploy/station:/entrees/depot/deploy/station:ro" \
  "$IMAGE" bash /banc/bascule-dedans.sh

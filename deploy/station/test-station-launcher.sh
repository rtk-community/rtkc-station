#!/usr/bin/env bash
# Essais du lanceur des mises à jour A/B (station-launcher.sh), sans station ni hub :
#   bash deploy/station/test-station-launcher.sh
# Les « binaires » sont des scripts qui affichent leur nom ; le lanceur ne vérifie pas le format.
set -u
here=$(cd "$(dirname "$0")" && pwd)
L="$here/station-launcher.sh"
# Garde (--launcher-guard) : celui de la Station C (make -C c_port test-station-c), ou le programme
# donné par STATION_TEST_GUARD.
export STATION_TEST_GUARD="${STATION_TEST_GUARD:-$here/../../c_port/build-station17/c-seul/rtkc-station}"
[ -x "$STATION_TEST_GUARD" ] || { echo "Binaire natif requis pour le garde : make -C c_port test-station-c, ou STATION_TEST_GUARD=<programme>" >&2; exit 1; }
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fails=0
ok()   { printf '  ok  %s\n' "$*"; }
fail() { printf '  ÉCHEC %s\n' "$*"; fails=$((fails + 1)); }

mkbin() { # chemin nom
  mkdir -p "$(dirname "$1")"
  printf '#!/bin/sh\nif [ "$1" = --launcher-guard ]; then exec "$STATION_TEST_GUARD" "$@"; fi\necho "%s $*"\n' "$2" > "$1"
  chmod 755 "$1"
}
run() { STATION_BASE_DIR="$T/base" STATION_UPDATE_MAX_ATTEMPTS=3 STATION_UPDATE_MAX_AGE_S=900 \
          bash "$L" "$T/installed/rtkc-station" --arg 2>"$T/err"; }

mkbin "$T/installed/rtkc-station" installed
B="$T/base/bin"

# 1. Aucune version poussée : le binaire installé, avec ses arguments ; empreinte enregistrée.
out=$(run)
[ "$out" = "installed --arg" ] && ok "sans version poussée : binaire installé" || fail "1 : $out"
[ -s "$B/installed.sha256" ] && ok "empreinte du binaire installé enregistrée" || fail "1 : empreinte"

# Stable installed binary: no rewritten marker; sync failures prevent execution.
inode=$(stat -c %i "$B/installed.sha256")
run >/dev/null
[ "$(stat -c %i "$B/installed.sha256")" = "$inode" ] && ok "empreinte stable non réécrite" || fail "empreinte réécrite"
mkdir -p "$T/fault"
printf '#!/bin/sh\nexit 1\n' > "$T/fault/sync"
chmod 755 "$T/fault/sync"
rm "$B/installed.sha256"
if PATH="$T/fault:$PATH" run >"$T/fault/out"; then fail "sync refusé mais lancement permis"; else
  [ ! -s "$T/fault/out" ] && ok "échec sync empêche lancement" || fail "binaire lancé après sync refusé"
fi
run >/dev/null

# 2. Version poussée par le hub (bin/current) : c'est elle qui est lancée.
mkbin "$B/9.9.9/rtkc-station" v999
mkbin "$B/system/rtkc-station" system
ln -sfn 9.9.9 "$B/current"; ln -sfn system "$B/previous"
out=$(run)
[ "$out" = "v999 --arg" ] && ok "bin/current lancé" || fail "2 : $out"

# 3. Bascule en attente : compteur de démarrages incrémenté, nouvelle version lancée.
now=$(date -u +%Y-%m-%dT%H:%M:%S.123456789Z)
printf '{\n  "update_id": 7,\n  "version": "9.9.9",\n  "applied_at_utc": "%s",\n  "attempts": 0\n}\n' "$now" > "$B/pending.json"
out=$(run)
grep -q '"attempts": 1' "$B/pending.json" && [ "$out" = "v999 --arg" ] && ok "confirmation attendue : démarrage 1/3" || fail "3 : $out $(cat "$B/pending.json")"
run >/dev/null; run >/dev/null
out=$(run)
if [ "$out" = "system --arg" ] && [ -f "$B/rollback.json" ] && [ ! -f "$B/pending.json" ] \
   && [ "$(readlink "$B/current")" = system ] && grep -q '"update_id": 7' "$B/rollback.json"; then
  ok "4e démarrage sans confirmation : retour à bin/previous, rollback.json écrit"
else
  fail "3b : $out $(ls "$B")"
fi

# 4. Bascule trop ancienne : retour arrière dès le premier démarrage.
rm -f "$B/rollback.json"; ln -sfn 9.9.9 "$B/current"
printf '{"update_id": 8, "version": "9.9.9", "applied_at_utc": "2020-01-01T00:00:00Z", "attempts": 0}\n' > "$B/pending.json"
out=$(run)
[ "$out" = "system --arg" ] && grep -q '"update_id": 8' "$B/rollback.json" && ok "bascule de plus de 15 min : retour arrière" || fail "4 : $out"

# 5. Le binaire installé change (nouvelle image, install.sh) : il reprend la main.
rm -f "$B/rollback.json"; ln -sfn 9.9.9 "$B/current"; ln -sfn system "$B/previous"
run >/dev/null   # empreinte de l'ancien binaire installé
mkbin "$T/installed/rtkc-station" installed-v2
out=$(run)
if [ "$out" = "installed-v2 --arg" ] && [ ! -e "$B/current" ] && [ ! -e "$B/previous" ] \
   && ls "$B/history/" | grep -q installed-changed; then
  ok "binaire installé changé : il remplace la version du hub (historique gardé)"
else
  fail "5 : $out $(ls "$B")"
fi
out=$(run)
[ "$out" = "installed-v2 --arg" ] && ok "et reste lancé aux démarrages suivants" || fail "5b : $out"

# 6. Binaire installé changé pendant une bascule en attente : la bascule n'est pas touchée.
mkbin "$B/9.9.10/rtkc-station" v9910
ln -sfn 9.9.10 "$B/current"
printf '{"update_id": 9, "version": "9.9.10", "applied_at_utc": "%s", "attempts": 0}\n' "$now" > "$B/pending.json"
mkbin "$T/installed/rtkc-station" installed-v3
out=$(run)
[ "$out" = "v9910 --arg" ] && [ -L "$B/current" ] && ok "bascule en attente préservée si le binaire installé change" || fail "6 : $out"

# 7. Version courante inexécutable : repli sur le binaire installé.
rm -f "$B/pending.json"; ln -sfn absente "$B/current"
out=$(run)
[ "$out" = "installed-v3 --arg" ] && ok "version courante absente : binaire installé" || fail "7 : $out"

# 8. Disque plein (df et écritures simulés) : la Station démarre toujours, sans rien changer.
mkdir -p "$T/plein"
printf '#!/bin/sh\nprintf " Avail\\n     0\\n"\n' > "$T/plein/df"
printf '#!/bin/sh\nexit 1\n' > "$T/plein/mktemp"
chmod 755 "$T/plein/df" "$T/plein/mktemp"
plein() { PATH="$T/plein:$PATH" run; }
ln -sfn 9.9.9 "$B/current"; ln -sfn system "$B/previous"
[ "$(plein)" = "v999 --arg" ] && ok "disque plein : version courante lancée" || fail "8 : $(cat "$T/err")"
printf '{"update_id": 10, "version": "9.9.9", "applied_at_utc": "%s", "attempts": 0}\n' "$now" > "$B/pending.json"
avant=$(sha256sum "$B/pending.json")
if [ "$(plein)" = "system --arg" ] && [ "$(sha256sum "$B/pending.json")" = "$avant" ] && [ "$(readlink "$B/current")" = 9.9.9 ]; then
  ok "disque plein pendant une mise à jour : version précédente lancée, mise à jour gardée"
else
  fail "8b : $(cat "$T/err")"
fi
out=$(run)
[ "$out" = "v999 --arg" ] && grep -q '"attempts": 1' "$B/pending.json" && ok "place revenue : la mise à jour reprend" || fail "8c : $out"
# Place revenue après le délai : mise à jour abandonnée, et le compte rendu dit qu'elle n'a pas été lancée.
rm -f "$B/rollback.json"
printf '{"update_id": 11, "version": "9.9.9", "applied_at_utc": "%s", "attempts": 0}\n' "$(date -u -d '-20 minutes' +%Y-%m-%dT%H:%M:%SZ)" > "$B/pending.json"
[ "$(plein)" = "system --arg" ] && [ ! -e "$B/rollback.json" ] || fail "8c, avant : $(cat "$T/err")"
[ "$(run)" = "system --arg" ] && grep -q '"update_id": 11.*jamais lancée' "$B/rollback.json" && ! grep -q 'pas de confirmation' "$B/rollback.json" \
  && ok "place revenue trop tard : version précédente gardée, raison juste" || fail "8c, tard : $(cat "$B/rollback.json")"
rm -f "$B/rollback.json"; ln -sfn 9.9.9 "$B/current"; ln -sfn system "$B/previous"
rm -f "$B/pending.json"
mkbin "$T/installed/rtkc-station" installed-v4
[ "$(plein)" = "installed-v4 --arg" ] && [ -L "$B/current" ] && ok "disque plein, binaire installé changé : il est lancé" || fail "8d : $(cat "$T/err")"
[ "$(run)" = "installed-v4 --arg" ] && [ ! -e "$B/current" ] && ok "place revenue : changement noté" || fail "8e"
rm -f "$B/installed.sha256"
[ "$(plein)" = "installed-v4 --arg" ] && ok "disque plein au premier démarrage : binaire installé lancé" || fail "8f : $(cat "$T/err")"
ln -sfn 9.9.9 "$B/current"
[ "$(plein)" = "v999 --arg" ] && ok "disque plein, empreinte absente : version courante lancée" || fail "8g : $(cat "$T/err")"

[ "$fails" -eq 0 ] && echo "lanceur : tous les essais passent" || { echo "lanceur : $fails échec(s)"; exit 1; }

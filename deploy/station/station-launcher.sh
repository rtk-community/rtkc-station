#!/usr/bin/env bash
# Lanceur de Station de RTK Community (contrat 17, mises à jour A/B).
#
#   station-launcher.sh <binaire installé> [arguments de la station…]
#
# Exécuté par systemd (ExecStart) à la place du binaire. Il choisit la version à lancer :
#   - <base>/bin/current/rtkc-station si une mise à jour a été installée par la station ;
#   - sinon le binaire installé par install.sh (/usr/local/bin/rtkc-station[-master]).
# Et il tranche les mises à jour non confirmées : si <base>/bin/pending.json existe, la station
# a basculé vers une nouvelle version qui doit confirmer (rendre compte au hub) ; au-delà de
# MAX_ATTEMPTS démarrages ou de MAX_AGE_S secondes sans confirmation, le lanceur revient à la
# version précédente (bin/previous), écrit bin/rollback.json et relance. La station rapporte
# alors « rolled_back » au hub.
#
# Quand le binaire installé change (nouvelle image Docker, install.sh relancé), c'est lui qui
# reprend la main : bin/current est oublié, sinon une version poussée par le hub masquerait pour
# toujours celle que l'opérateur vient d'installer. L'empreinte du binaire installé est gardée
# dans bin/installed.sha256.
#
# Conteneur Docker : ENTRYPOINT de l'image (deploy/docker/station.Dockerfile), avec
# STATION_BASE_DIR sur le volume persistant et « restart: unless-stopped » (les codes 75, mise à
# jour appliquée, 76, configuration corrigée depuis l'interface, et 77, mise à jour du récepteur
# en attente — exécutée au démarrage suivant, contrat 18 —, relancent).
#
# Variables : STATION_BASE_DIR (défaut /var/lib/rtkc-station), STATION_UPDATE_MAX_ATTEMPTS (3),
# STATION_UPDATE_MAX_AGE_S (900). Garde du binaire installé, bash et coreutils requis.
set -uo pipefail
export LC_ALL=C

# The installed native binary acquires the same lock as Rust before any mutation.
# Its inherited descriptors survive only this preparation phase.
if [ "${1:-}" != --native-guarded ]; then
  installed="${1:?binaire installé attendu en premier argument}"
  exec "$installed" --launcher-guard "$0" "$@"
fi
shift
BIN_FD="${1:?descripteur du dossier attendu}"; shift
LOCK_FD="${1:?descripteur du verrou attendu}"; shift
HISTORY_FD="${1:?descripteur historique attendu}"; shift
[[ "$HISTORY_FD" =~ ^[0-9]{2,4}$ ]] || exit 78
HISTORY="/proc/self/fd/$HISTORY_FD"
[ -d "$HISTORY" ] || exit 78
[[ "$BIN_FD" =~ ^[0-9]{2,4}$ && "$LOCK_FD" =~ ^[0-9]{2,4}$ ]] || exit 78
BIN="/proc/self/fd/$BIN_FD"
[ -d "$BIN" ] && [ -f "/proc/self/fd/$LOCK_FD" ] || exit 78
CURRENT_NAME="${1:?version courante attendue}"; shift
CURRENT_FD="${1:?descripteur courant attendu}"; shift
PREVIOUS_NAME="${1:?version précédente attendue}"; shift
PREVIOUS_FD="${1:?descripteur précédent attendu}"; shift
for fd in "$CURRENT_FD" "$PREVIOUS_FD"; do
  [[ "$fd" == - || "$fd" =~ ^[0-9]{2,4}$ ]] || exit 78
done
INSTALLED="${1:?binaire installé attendu}"; shift
MAX_ATTEMPTS="${STATION_UPDATE_MAX_ATTEMPTS:-3}"
MAX_AGE_S="${STATION_UPDATE_MAX_AGE_S:-900}"
log() { printf 'station-launcher: %s\n' "$*" >&2; }
# Disque plein : moins de 64 Kio libres pour ce compte, et un petit fichier ne s'écrit pas. Toute autre
# erreur d'écriture arrête le lanceur, comme avant.
disque_plein() {
  local libre tmp r=0
  libre=$(df --output=avail -B1 -- "$BIN/." 2>/dev/null | tail -n 1 | tr -d ' ') || return 1
  [[ "$libre" =~ ^[0-9]{1,18}$ ]] && [ "$libre" -lt 65536 ] || return 1
  tmp=$(mktemp "$BIN/.launcher.XXXXXXXX") || return 0
  { printf '%8192s' '' > "$tmp"; } 2>/dev/null && r=1
  rm -f -- "$tmp"
  return "$r"
}
for directory in "$BIN/system"; do
  if [ -L "$directory" ] || { [ -e "$directory" ] && [ ! -d "$directory" ]; }; then
    log "dossier du lanceur non ordinaire"; exit 78
  fi
done
run_selected() {
  # Release before exec: the long-running service must be able to update again.
  exec {LOCK_FD}>&-
  exec {HISTORY_FD}>&-
  for fd in "$CURRENT_FD" "$PREVIOUS_FD"; do
    if [ "$fd" != - ] && [ "$1" != "/proc/self/fd/$fd" ]; then exec {fd}>&-; fi
  done
  exec "$@"
}

# Sous verrou, un marqueur ordinaire incomplet interdit tout choix de version et toute
# écriture. Le programme installé est celui qui a démarré le lanceur.
repli() {
  export STATION_SERVICE_DEGRADE="$1"
  log "$2. Programme installé lancé, mises à jour suspendues."
  shift 2
  run_selected "$INSTALLED" "$@"
  exit 78
}

retained_target() {
  if [ "$1" = "$CURRENT_NAME" ] && [ "$CURRENT_FD" != - ]; then
    printf '/proc/self/fd/%s' "$CURRENT_FD"
  elif [ "$1" = "$PREVIOUS_NAME" ] && [ "$PREVIOUS_FD" != - ]; then
    printf '/proc/self/fd/%s' "$PREVIOUS_FD"
  else return 1; fi
}

for link in "$BIN/current" "$BIN/previous"; do
  if [ -L "$link" ]; then
    version=$(readlink -- "$link") || exit 78
    if [[ ! "$version" =~ ^[A-Za-z0-9][A-Za-z0-9._+-]{0,127}$ ]] || [[ "$version" == *..* ]] || [ -L "$BIN/$version" ] || [ -L "$BIN/$version/rtkc-station" ]; then
      log "cible de version invalide"; exit 78
    fi
  elif [ -e "$link" ]; then
    log "sélection de version non ordinaire"; exit 78
  fi
done

# Publication privée : remplace l'entrée du compte rendu, jamais la cible d'un lien.
publish_metadata() {
  local tmp
  tmp=$(mktemp "$(dirname -- "$1")/.launcher.XXXXXXXX") || return 1
  if ! printf '%s\n' "$2" > "$tmp" || ! sync -- "$tmp" || ! mv -Tf -- "$tmp" "$1"; then
    rm -f -- "$tmp"; return 1
  fi
  sync -- "$(dirname -- "$1")"
}

# Réservation exclusive : deux opérations dans la même seconde ne s'écrasent pas.
reserve_history() {
  mktemp "$HISTORY/$(date -u +%Y%m%dT%H%M%SZ)-$1-XXXXXXXX.json"
}

select_version() {
  local tmp
  tmp=$(mktemp "$BIN/.current.XXXXXXXX") || return 1
  if ! ln -s -- "$1" "$tmp.link" || ! mv -Tf -- "$tmp.link" "$BIN/current"; then
    rm -f -- "$tmp" "$tmp.link"; return 1
  fi
  rm -f -- "$tmp"
  sync -- "$BIN"
}

# Never evaluate stored text as a Bash arithmetic expression (array subscripts
# can execute command substitutions). Bound it before converting decimal digits.
decimal() {
  [[ "$1" =~ ^[0-9]{1,9}$ ]] || return 1
  printf '%s' "$((10#$1))"
}
MAX_ATTEMPTS=$(decimal "$MAX_ATTEMPTS") || { log "limite de démarrages invalide"; exit 78; }
MAX_AGE_S=$(decimal "$MAX_AGE_S") || { log "limite de durée invalide"; exit 78; }
if [ "$MAX_ATTEMPTS" -eq 0 ] || [ "$MAX_AGE_S" -eq 0 ]; then
  log "les limites doivent être positives"
  exit 78
fi

# Bounded snapshot of local metadata, not a receiver or service read.
read_metadata() {
  [ ! -L "$1" ] && [ -f "$1" ] || return 1
  local size; size=$(stat -c %s -- "$1") || return 1
  [[ "$size" =~ ^[0-9]{1,9}$ ]] && [ "$size" -le 65536 ] || return 1
  # Bash retire les NUL des substitutions : les convertir en un octet interdit
  # par les grammaires ci-dessous évite de rendre valide un marqueur corrompu.
  timeout 2 dd if="$1" iflag=nofollow,nonblock,count_bytes count=65537 status=none | tr '\000' '\001'
}
PENDING=""
if [ -e "$BIN/pending.json" ] || [ -L "$BIN/pending.json" ]; then
  PENDING=$(read_metadata "$BIN/pending.json") || { log "marqueur de mise à jour illisible"; exit 78; }
  [ "${#PENDING}" -le 65536 ] || { log "marqueur de mise à jour trop long"; exit 78; }
fi

# Grammaire volontairement restreinte au marqueur plat produit par Station.
# Pas de coercition chaîne/nombre, doublon, champ imbriqué ni fragment JSON ignoré.
declare -A pending_fields=()
PENDING_OTHER=""
parse_pending() {
  local rest="$PENDING" key value token
  local opening='^[[:space:]]*\{[[:space:]]*'
  local field='^"([a-z_][a-z_0-9]*)"[[:space:]]*:[[:space:]]*("[A-Za-z0-9._+:/ -]*"|0|[1-9][0-9]*)[[:space:]]*'
  local end='^\}[[:space:]]*$' comma='^,[[:space:]]*'
  [[ "$rest" =~ $opening ]] || return 1
  rest=${rest:${#BASH_REMATCH[0]}}
  while :; do
    [[ "$rest" =~ $field ]] || return 1
    token=${BASH_REMATCH[0]}; key=${BASH_REMATCH[1]}; value=${BASH_REMATCH[2]}
    [[ ! -v pending_fields[$key] ]] || return 1
    case "$key" in
      attempts) [[ "$value" =~ ^(0|[1-9][0-9]{0,8})$ ]] || return 1 ;;
      update_id) [[ "$value" =~ ^(0|[1-9][0-9]{0,18})$ ]] || return 1 ;;
      confirm_within_s) [[ "$value" =~ ^(0|[1-9][0-9]{0,8})$ ]] || return 1 ;;
      origin) [[ "$value" == '"manual"' ]] || return 1 ;;
      sha256) [[ "$value" =~ ^\"[a-f0-9]{64}\"$ ]] || return 1 ;;
      version) [[ "$value" =~ ^\"[A-Za-z0-9][A-Za-z0-9._+-]{0,127}\"$ ]] || return 1 ;;
      applied_at_utc)
        [[ "$value" =~ ^\"[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(\.[0-9]{1,9})?(Z|[+-][0-9]{2}:[0-9]{2})\"$ ]] || return 1
        date -u -d "${value:1:${#value}-2}" +%s >/dev/null 2>&1 || return 1 ;;
      *) return 1 ;;
    esac
    pending_fields[$key]=$value
    if [ "$key" != attempts ]; then PENDING_OTHER+="\"$key\": $value,"; fi
    rest=${rest:${#token}}
    [[ "$rest" =~ $end ]] && break
    [[ "$rest" =~ $comma ]] || return 1
    rest=${rest:${#BASH_REMATCH[0]}}
  done
  [[ -v pending_fields[attempts] && -v pending_fields[update_id] ]]
}
json_get() { # fichier clé : valeurs déjà analysées, jamais grep sur du JSON arbitraire
  local value=${pending_fields[$2]:-}
  value=${value#\"}; value=${value%\"}
  printf '%s' "$value"
}
if [ -e "$BIN/pending.json" ] || [ -L "$BIN/pending.json" ]; then
  parse_pending || repli en_attente "Marqueur de mise à jour incomplet" "$@"
fi

rollback() { # raison
  local reason="$1" ver="?"
  local id; id=$(json_get "$BIN/pending.json" update_id); [ -n "$id" ] || id=0
  [[ "$id" =~ ^(0|[1-9][0-9]{0,18})$ ]] || { log "identifiant de mise à jour invalide"; exit 78; }
  [ -L "$BIN/current" ] && ver=$(readlink "$BIN/current")
  if [ -L "$BIN/previous" ] && retained_target "$(readlink "$BIN/previous")" >/dev/null; then
    local prev; prev=$(readlink "$BIN/previous")
    select_version "$prev" || { log "sélection du retour arrière impossible"; exit 78; }
    log "retour arrière : $ver → $prev ($reason)"
  else
    rm -f "$BIN/current"
    log "retour arrière : $ver → binaire installé ($reason)"
  fi
  local payload
  payload=$(printf '{"update_id": %s, "version": "%s", "reason": "%s", "at_utc": "%s"}' \
    "$id" "$ver" "$reason" "$(date -u +%Y-%m-%dT%H:%M:%SZ)")
  publish_metadata "$BIN/rollback.json" "$payload" || { log "compte rendu de retour arrière impossible"; exit 78; }
  local history
  history=$(reserve_history pending-rolled-back) || exit 78
  if ! mv -Tf -- "$BIN/pending.json" "$history"; then
    rm -f -- "$history"; exit 78
  fi
  sync -- "$history" "$HISTORY" "$BIN" || exit 78
}

prev_sha=""
if [ -e "$BIN/installed.sha256" ] || [ -L "$BIN/installed.sha256" ]; then
  prev_sha=$(read_metadata "$BIN/installed.sha256") || { log "empreinte installée illisible"; exit 78; }
  if [[ ! "$prev_sha" =~ ^[0-9a-f]{64}$ ]]; then
    # Sans version posée ni mise à jour en attente, elle ne protège rien : elle est réécrite plus bas.
    if [ -L "$BIN/current" ] || [ -f "$BIN/pending.json" ]; then
      repli empreinte "Empreinte installée invalide" "$@"
    fi
    log "empreinte installée invalide : réécrite"
    prev_sha=""
  fi
fi

# Disque plein : aucun marqueur ne peut s'écrire, et la diffusion ne doit pas s'arrêter pour cela. Rien
# n'est changé. Une mise à jour en attente est essayée si la place revient avant MAX_AGE_S ; après, elle est
# abandonnée, et le compte rendu dit qu'elle n'a jamais été lancée.
if disque_plein; then
  if [ -f "$BIN/pending.json" ]; then
    # Sans compteur de démarrages, la nouvelle version ne pourrait pas être jugée : celle d'avant sert.
    avant=""
    if [ -L "$BIN/previous" ]; then avant=$(retained_target "$(readlink "$BIN/previous")") || avant=""; fi
    if [ -z "$avant" ] || [ ! -x "$avant" ]; then avant="$INSTALLED"; fi
    log "disque plein : mise à jour suspendue, version précédente lancée"
    run_selected "$avant" "$@"
  fi
  empreinte=$(read_metadata "$BIN/installed.sha256") || empreinte=""
  actuelle=$(sha256sum "$INSTALLED" | cut -d' ' -f1) || actuelle=""
  if [ ! -L "$BIN/current" ] || { [ -n "$empreinte" ] && [ "$actuelle" != "$empreinte" ]; }; then
    log "disque plein : programme installé lancé, sans noter son empreinte"
    run_selected "$INSTALLED" "$@"
  fi
  courant=$(retained_target "$(readlink "$BIN/current")") || courant=""
  if [ -z "$courant" ] || [ ! -x "$courant" ]; then courant="$INSTALLED"; fi
  log "disque plein : rien n'est noté"
  run_selected "$courant" "$@"
fi

# Binaire installé changé par l'opérateur : il prime sur une version poussée par le hub.
if [ -r "$INSTALLED" ] && command -v sha256sum >/dev/null 2>&1; then
  inst_sha=$(sha256sum "$INSTALLED" | cut -d' ' -f1) || {
    log "calcul de l'empreinte installée impossible"; exit 78;
  }
  [[ "$inst_sha" =~ ^[0-9a-f]{64}$ ]] || {
    log "empreinte calculée invalide"; exit 78;
  }
  if [ -n "$prev_sha" ] && [ "$inst_sha" != "$prev_sha" ] && [ -L "$BIN/current" ] && [ ! -f "$BIN/pending.json" ]; then
    log "binaire installé changé (image ou install.sh) : il remplace la version du hub $(readlink "$BIN/current")"
    payload=$(printf '{"replaced": "%s", "at_utc": "%s"}' "$(readlink "$BIN/current")" "$(date -u +%Y-%m-%dT%H:%M:%SZ)")
    history=$(reserve_history installed-changed) || exit 78
    if ! publish_metadata "$history" "$payload"; then
      rm -f -- "$history"; exit 78
    fi
    rm -f "$BIN/current" "$BIN/previous"
    # Retain old backups: subsequent updates create a unique fresh snapshot.
    # Never recursively delete a directory during service startup.
  fi
  if [ "$inst_sha" != "$prev_sha" ]; then
    mkdir -p "$BIN" || exit 78
    publish_metadata "$BIN/installed.sha256" "$inst_sha" || {
      log "empreinte installée non enregistrée"; exit 78;
    }
  fi
fi

if [ -f "$BIN/pending.json" ]; then
  attempts=$(json_get "$BIN/pending.json" attempts); [ -n "$attempts" ] || attempts=0
  attempts=$(decimal "$attempts") || { log "compteur de démarrages invalide"; exit 78; }
  attempts=$((attempts + 1))
  started=$(json_get "$BIN/pending.json" applied_at_utc)
  age=0
  if [ -n "$started" ]; then
    s_epoch=$(date -u -d "$started" +%s 2>/dev/null || echo 0)
    [ "$s_epoch" -gt 0 ] && age=$(( $(date -u +%s) - s_epoch ))
  fi
  if [ "$attempts" -gt "$MAX_ATTEMPTS" ]; then
    rollback "$attempts démarrages sans confirmation"
  elif [ "$age" -gt "$MAX_AGE_S" ] && [ "$attempts" -eq 1 ]; then
    rollback "nouvelle version jamais lancée en $age s (disque plein ou machine arrêtée)"
  elif [ "$age" -gt "$MAX_AGE_S" ]; then
    rollback "pas de confirmation en $age s"
  else
    # Publication du cliché validé : le compteur est nécessairement un entier unique.
    publish_metadata "$BIN/pending.json" "{${PENDING_OTHER}\"attempts\": $attempts}" || {
      log "compteur de démarrages non enregistré"; exit 78;
    }
    log "mise à jour en attente de confirmation (démarrage $attempts/$MAX_ATTEMPTS, $age s)"
  fi
fi

if [ -L "$BIN/current" ]; then
  selected=$(readlink "$BIN/current")
  target=$(retained_target "$selected") || target=""
  if [ -n "$target" ] && [ -x "$target" ]; then
    run_selected "$target" "$@"
  fi
  log "version courante inexécutable ($target), binaire installé utilisé"
fi
run_selected "$INSTALLED" "$@"

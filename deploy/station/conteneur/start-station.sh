#!/bin/sh
# Station de RTK Community en conteneur, sans docker compose ni udev : routeur Teltonika RUTC (RutOS),
# Raspberry Pi ou tout hôte Linux arm64/amd64 avec Docker.
#
# Chaque récepteur est désigné par ce qui ne change pas d'un démarrage à l'autre :
#   serial:<numéro>   numéro de série USB du récepteur (ou de son convertisseur USB-série)
#   port:<chemin>     port USB physique, p. ex. port:1-1.3 (convertisseurs sans numéro de série)
#   /dev/...          chemin explicite (déconseillé : les ttyUSBx changent après un redémarrage USB)
#
# Variables (à mettre dans station.env à côté de ce script, ou dans l'environnement) :
#   STATION_DATA      dossier persistant, sur un support ext4 (défaut : /mnt/mmcblk0p3/rtkc)
#   STATION_RECEIVERS liste « nom=désignation », p. ex. "ttyGNSS=serial:FT9X2ABC ttyGNSS2=port:1-1.4"
#                     le récepteur apparaît dans le conteneur sous /dev/<nom>
#   STATION_IMAGE     image à lancer (défaut : rtkc-station:latest)
#   STATION_PORT      port de l'interface sur l'hôte (défaut : 8080)
#   STATION_NAME      nom du conteneur (défaut : rtkc-station)
#   STATION_LOCAL_NETWORKS  réseaux de confiance qui gardent l'accès libre à la page (défaut : aucun)
#   SYSFS, DEVROOT    racines de sysfs et de /dev (défauts : /sys, /dev ; servent aux essais)
#
# Usage :
#   start-station.sh            crée (ou recrée) le conteneur
#   start-station.sh --check    ne recrée le conteneur que si un récepteur a changé de port
#                               (à lancer chaque minute par cron : reprise après un redémarrage USB)
#   start-station.sh --list     liste les ports série vus, avec numéro de série et port USB
#   start-station.sh --resolve <désignation>   affiche le périphérique trouvé (essai)
set -eu

here=$(cd "$(dirname "$0")" && pwd)
if [ -f "$here/station.env" ]; then
    # shellcheck source=/dev/null
    . "$here/station.env"
fi

STATION_DATA=${STATION_DATA:-/mnt/mmcblk0p3/rtkc}
STATION_RECEIVERS=${STATION_RECEIVERS:-}
STATION_IMAGE=${STATION_IMAGE:-rtkc-station:latest}
STATION_PORT=${STATION_PORT:-8080}
STATION_NAME=${STATION_NAME:-rtkc-station}
STATION_LOCAL_NETWORKS=${STATION_LOCAL_NETWORKS:-}
SYSFS=${SYSFS:-/sys}
DEVROOT=${DEVROOT:-/dev}

say() { printf '%s\n' "$*" >&2; }
die() { say "erreur : $*"; exit 1; }

# Pour un port série (ttyUSB0, ttyACM1…), affiche « numéro_de_série port_usb » en remontant sysfs
# jusqu'au périphérique USB. Numéro absent : « - ».
tty_info() {
    d=$(readlink -f "$SYSFS/class/tty/$1/device" 2>/dev/null) || return 1
    port=""
    serial="-"
    while [ -n "$d" ] && [ "$d" != "/" ] && [ "$d" != "$SYSFS" ]; do
        b=$(basename "$d")
        # Interface USB : « 1-1.3:1.0 » ; périphérique : « 1-1.3 ».
        case "$b" in
            *-*:*) [ -z "$port" ] && port=$b ;;
            [0-9]*-[0-9]*)
                [ -z "$port" ] && port=$b
                if [ -f "$d/serial" ]; then
                    serial=$(cat "$d/serial")
                fi
                break
                ;;
        esac
        d=$(dirname "$d")
    done
    [ -n "$port" ] || return 1
    printf '%s %s\n' "$serial" "$port"
}

list_ttys() {
    for p in "$SYSFS"/class/tty/ttyUSB* "$SYSFS"/class/tty/ttyACM*; do
        [ -e "$p" ] || continue
        n=$(basename "$p")
        if info=$(tty_info "$n"); then
            printf '%s %s\n' "$n" "$info"
        fi
    done
}

# Désignation → /dev/ttyXXX (un seul résultat, sinon erreur avec les candidats).
resolve() {
    spec=$1
    case "$spec" in
        /dev/*)
            [ -e "$spec" ] || die "$spec absent"
            readlink -f "$spec"
            return
            ;;
        serial:*) want=${spec#serial:}; field=2 ;;
        port:*) want=${spec#port:}; field=3 ;;
        *) die "désignation inconnue : $spec (serial:…, port:… ou /dev/…)" ;;
    esac
    hits=$(list_ttys | awk -v f="$field" -v w="$want" '
        f == 2 && $2 == w { print $1 }
        f == 3 && ($3 == w || index($3, w ":") == 1) { print $1 }')
    count=$(printf '%s' "$hits" | grep -c . || true)
    if [ "$count" -eq 0 ]; then
        die "aucun port série pour $spec (voir --list)"
    elif [ "$count" -gt 1 ]; then
        say "plusieurs ports série pour $spec :"
        for h in $hits; do say "  $h $(tty_info "$h")"; done
        die "préciser l'interface, p. ex. port:<chemin>:1.0"
    fi
    printf '%s/%s\n' "$DEVROOT" "$hits"
}

# « nom=désignation … » → « nom=/dev/ttyXXX … », dans l'ordre.
resolve_all() {
    out=""
    for item in $STATION_RECEIVERS; do
        name=${item%%=*}
        spec=${item#*=}
        if [ "$name" = "$item" ] || [ -z "$name" ]; then
            die "entrée sans nom : $item (nom=désignation)"
        fi
        dev=$(resolve "$spec")
        out="$out $name=$dev"
    done
    printf '%s\n' "${out# }"
}

create() {
    mapping=$1
    command -v docker >/dev/null || die "docker introuvable"
    mkdir -p "$STATION_DATA/config" "$STATION_DATA/data"
    fs=$(stat -f -c %T "$STATION_DATA" 2>/dev/null || echo "?")
    case "$fs" in
        ext2/ext3 | ext4 | ext*) ;;
        *) say "attention : $STATION_DATA est en « $fs » ; ext4 conseillé (droits et liens)" ;;
    esac
    # --stop-timeout : l'arrêt attend la fin de l'écriture du firmware d'un récepteur (10 s sinon).
    set -- --name "$STATION_NAME" --restart unless-stopped --stop-timeout 1800 \
        --read-only --cap-drop ALL --security-opt no-new-privileges:true \
        -p "$STATION_PORT:8080" \
        -v "$STATION_DATA/config:/etc/rtkc-station" \
        -v "$STATION_DATA/data:/var/lib/rtkc-station" \
        --label "rtkc.receivers=$mapping" \
        -e STATION_OOM=continue
    if [ -n "$STATION_LOCAL_NETWORKS" ]; then
        set -- "$@" -e "STATION_LOCAL_NETWORKS=$STATION_LOCAL_NETWORKS"
    fi
    for item in $mapping; do
        name=${item%%=*}
        dev=${item#*=}
        # Le conteneur tourne sans droits : il reçoit le groupe propriétaire du port série.
        gid=$(stat -c %g "$dev")
        set -- "$@" --device "$dev:/dev/$name" --group-add "$gid"
    done
    docker rm -f "$STATION_NAME" >/dev/null 2>&1 || true
    docker run -d "$@" "$STATION_IMAGE" >/dev/null
    say "conteneur $STATION_NAME lancé : $mapping"
    say "interface : http://<adresse>:$STATION_PORT"
    say "premier mot de passe : docker exec -it $STATION_NAME rtkc-station --reset-password, puis docker restart $STATION_NAME"
}

case "${1:-}" in
    --list)
        printf '%-10s %-24s %s\n' PORT NUMERO_DE_SERIE PORT_USB
        list_ttys | while read -r n s p; do printf '%-10s %-24s %s\n' "$n" "$s" "$p"; done
        ;;
    --resolve)
        resolve "${2:?désignation attendue}"
        ;;
    --check)
        [ -n "$STATION_RECEIVERS" ] || die "STATION_RECEIVERS vide"
        mapping=$(resolve_all)
        current=$(docker inspect -f '{{ index .Config.Labels "rtkc.receivers" }}' "$STATION_NAME" 2>/dev/null || true)
        running=$(docker inspect -f '{{ .State.Running }}' "$STATION_NAME" 2>/dev/null || echo false)
        if [ "$current" != "$mapping" ] || [ "$running" != "true" ]; then
            say "récepteurs : « $current » → « $mapping » ; recréation"
            create "$mapping"
        fi
        ;;
    "")
        [ -n "$STATION_RECEIVERS" ] || die "STATION_RECEIVERS vide (voir --list)"
        create "$(resolve_all)"
        ;;
    *)
        sed -n '2,25p' "$0" | sed 's/^# \{0,1\}//'
        exit 2
        ;;
esac

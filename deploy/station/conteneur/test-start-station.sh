#!/bin/sh
# Essais du choix des récepteurs de start-station.sh sur un faux sysfs (sans Docker ni matériel).
#   sh deploy/station/conteneur/test-start-station.sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT
fail=0

# Hub USB 1-1 : FTDI à numéro de série sur 1-1.2, CH340 sans numéro sur 1-1.3, récepteur à deux
# interfaces ACM (même numéro) sur 1-1.4, UM980 natif sur 1-1.5.
usb="$root/devices/platform/xhci/usb1/1-1"
mk_tty() { # nom chemin_interface [sous-dossier usb-serial]
    iface=$2
    if [ "${3:-}" = usbserial ]; then
        mkdir -p "$iface/$1"
        target="$iface/$1"
    else
        mkdir -p "$iface"
        target="$iface"
    fi
    mkdir -p "$root/class/tty/$1"
    ln -s "$target" "$root/class/tty/$1/device"
}
mkdir -p "$usb/1-1.2" "$usb/1-1.3" "$usb/1-1.4" "$usb/1-1.5"
echo FT9X2ABC > "$usb/1-1.2/serial"
echo UNI4DUO > "$usb/1-1.4/serial"
echo UM980XYZ > "$usb/1-1.5/serial"
mk_tty ttyUSB0 "$usb/1-1.2/1-1.2:1.0" usbserial
mk_tty ttyUSB1 "$usb/1-1.3/1-1.3:1.0" usbserial
mk_tty ttyACM0 "$usb/1-1.4/1-1.4:1.0"
mk_tty ttyACM1 "$usb/1-1.4/1-1.4:1.2"
mk_tty ttyACM2 "$usb/1-1.5/1-1.5:1.0"

run() { SYSFS=$root sh "$here/start-station.sh" "$@"; }
expect() { # attendu commande…
    want=$1
    shift
    got=$(run "$@" 2>/dev/null || echo ERREUR)
    if [ "$got" = "$want" ]; then
        echo "ok    $* → $got"
    else
        echo "ÉCHEC $* → $got (attendu $want)"
        fail=1
    fi
}

expect /dev/ttyUSB0 --resolve serial:FT9X2ABC
expect /dev/ttyUSB1 --resolve port:1-1.3
expect /dev/ttyACM2 --resolve serial:UM980XYZ
expect ERREUR --resolve serial:UNI4DUO        # deux interfaces : ambigu
expect /dev/ttyACM1 --resolve port:1-1.4:1.2
expect ERREUR --resolve serial:ABSENT
expect ERREUR --resolve port:1-1              # ne doit pas prendre 1-1.2, 1-1.3…
if run --list | grep -q "ttyUSB1 *- *1-1.3:1.0"; then
    echo "ok    --list (sans numéro de série)"
else
    echo "ÉCHEC --list"
    run --list
    fail=1
fi

# Création du conteneur et reprise (--check) avec un faux docker qui note ses arguments.
bin="$root/bin"
mkdir -p "$bin" "$root/dev" "$root/data"
for n in ttyUSB0 ttyUSB1 ttyUSB3 ttyACM0 ttyACM1 ttyACM2; do : > "$root/dev/$n"; done
cat > "$bin/docker" << 'EOS'
#!/bin/sh
case "$1" in
    rm) rm -f "$FAKE_DOCKER_STATE" ;;
    run) shift; printf '%s\n' "$*" > "$FAKE_DOCKER_STATE" ;;
    inspect)
        [ -f "$FAKE_DOCKER_STATE" ] || exit 1
        case "$3" in
            *Labels*) sed -n 's/.*--label rtkc.receivers=\(.*\) --device .*/\1/p' "$FAKE_DOCKER_STATE" ;;
            *Running*) echo true ;;
        esac ;;
esac
EOS
chmod +x "$bin/docker"
export FAKE_DOCKER_STATE="$root/state"
recv="ttyGNSS=serial:FT9X2ABC ttyGNSS2=port:1-1.3"
fake() {
    PATH="$bin:$PATH" SYSFS=$root DEVROOT=$root/dev STATION_DATA=$root/data \
        STATION_RECEIVERS=$recv sh "$here/start-station.sh" "$@" 2>/dev/null
}
check() { # libellé motif
    if grep -q -- "$2" "$FAKE_DOCKER_STATE" 2>/dev/null; then
        echo "ok    $1"
    else
        echo "ÉCHEC $1 : $(cat "$FAKE_DOCKER_STATE" 2>/dev/null)"
        fail=1
    fi
}
fake
check "création : récepteur par numéro de série" "--device $root/dev/ttyUSB0:/dev/ttyGNSS --group-add"
check "création : récepteur par port USB" "--device $root/dev/ttyUSB1:/dev/ttyGNSS2"
check "création : lecture seule, sans capacités" "--read-only --cap-drop ALL"
check "création : arrêt laissé à l'écriture d'un firmware" "--stop-timeout 1800"
if grep -q STATION_LOCAL_NETWORKS "$FAKE_DOCKER_STATE"; then
    echo "ÉCHEC création : aucun réseau déclaré, aucun transmis"
    fail=1
fi
export STATION_LOCAL_NETWORKS=192.168.1.0/24
fake
check "création : réseau de confiance transmis" "-e STATION_LOCAL_NETWORKS=192.168.1.0/24"
unset STATION_LOCAL_NETWORKS
fake
before=$(cat "$FAKE_DOCKER_STATE")
fake --check
if [ "$(cat "$FAKE_DOCKER_STATE")" = "$before" ]; then
    echo "ok    --check sans changement : conteneur gardé"
else
    echo "ÉCHEC --check a recréé sans raison"
    fail=1
fi
# Le récepteur FTDI passe de ttyUSB0 à ttyUSB3 après un redémarrage USB.
rm "$root/class/tty/ttyUSB0/device"
rmdir "$root/class/tty/ttyUSB0"
mv "$usb/1-1.2/1-1.2:1.0/ttyUSB0" "$usb/1-1.2/1-1.2:1.0/ttyUSB3"
mkdir -p "$root/class/tty/ttyUSB3"
ln -s "$usb/1-1.2/1-1.2:1.0/ttyUSB3" "$root/class/tty/ttyUSB3/device"
fake --check
check "--check après redémarrage USB : conteneur recréé sur ttyUSB3" "--device $root/dev/ttyUSB3:/dev/ttyGNSS "

exit $fail

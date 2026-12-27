#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# RTKC Station : démarrage d'une image en émulation (qemu-system-aarch64), sans rien y ajouter.
#
#   sudo essai-demarrage.sh <image.img> <virt|raspi3b> <dossier des journaux>
#
# virt    : image de l'Orange Pi sur la machine « virt » de QEMU, avec le noyau et l'initrd que
#           l'image contient (même noyau Debian ; U-Boot et le device tree de la carte sont sautés).
#           Son écran est une carte graphique virtuelle : l'Orange Pi Zero 3, elle, n'affiche rien en
#           HDMI avec ce noyau.
# raspi3b : image Raspberry Pi sur un Raspberry Pi 3B émulé, avec son noyau et son device tree (le
#           firmware du Raspberry Pi est sauté ; réseau par une carte USB émulée).
#
# Attendu : page de la Station servie sur le port 8080, connexion avec les identifiants de la fiche
# par SSH et au clavier sur l’écran (clavier français), Accueil ouvert sans connexion en local,
# root et mauvais mot de passe refusés, nom rtkc-station.local annoncé, aucun service en échec, carte
# agrandie, clés SSH et identifiant propres à la carte. Les journaux (console série, journal du
# système) restent dans le dossier donné, même en cas d'échec.
# Ce n'est PAS un essai de la vraie carte : ni U-Boot, ni son Ethernet, ni son USB ne sont essayés.
#
# L'image donnée n'est pas modifiée : une copie de 8 Gio (creuse) est démarrée, puis relue éteinte.
# Seul 127.0.0.1 est écouté (ports 18080 et 18022).
# shellcheck disable=SC2034,SC2016,SC2054  # contrôles : chaînes passées à eval ; options de QEMU
set -uo pipefail
# shellcheck source=deploy/station/image/commun.sh
. "$(dirname "$0")/commun.sh"

IMAGE="${1:?image}"; MACHINE="${2:?virt ou raspi3b}"; J="${3:?dossier des journaux}"
DELAI="${DELAI:-1200}"   # attente de la page, en secondes (émulation sans accélération)
mkdir -p "$J"
T="$(mktemp -d)"; M="$T/racine"; QEMU_PID=""
mkdir "$M"
# shellcheck disable=SC2317,SC2329  # appelée par trap
fin() {
  if [ -n "$QEMU_PID" ]; then kill "$QEMU_PID" 2>/dev/null; wait "$QEMU_PID" 2>/dev/null; fi
  umount "$M/boot/firmware" 2>/dev/null; umount "$M" 2>/dev/null
  rm -rf "$T"
}
trap fin EXIT
ECHECS=0
si() { if eval "$1"; then printf '[OK] %s\n' "$2"; else ECHECS=$((ECHECS + 1)); printf '[ÉCHEC] %s\n' "$2"; fi; }

cp --sparse=always "$IMAGE" "$T/carte.img"
truncate -s 8G "$T/carte.img"
monter() { # <options> : partition du système sur $M, amorçage dessous
  local d
  mapfile -t d < <(sfdisk -J "$T/carte.img" | python3 -I -c 'import json,sys
for p in json.load(sys.stdin)["partitiontable"]["partitions"]: print(p["start"] * 512, p["size"] * 512)')
  mount -o "$1,loop,offset=${d[1]% *},sizelimit=${d[1]#* }" "$T/carte.img" "$M" \
    && mount -o "ro,loop,offset=${d[0]% *},sizelimit=${d[0]#* }" "$T/carte.img" "$M/boot/firmware"
}

# Noyau, initrd et ligne de commande pris dans l'image ; seule la console série est ajoutée.
monter ro || { echo "image illisible" >&2; exit 1; }
NET="user,id=n,hostfwd=tcp:127.0.0.1:18080-:8080,hostfwd=tcp:127.0.0.1:18022-:22"
case "$MACHINE" in
  virt)
    cp "$M/$(awk '$1 == "linux" { print $2; exit }' "$M/boot/extlinux/extlinux.conf")" "$T/noyau"
    cp "$M/$(awk '$1 == "initrd" { print $2; exit }' "$M/boot/extlinux/extlinux.conf")" "$T/initrd"
    ligne="$(awk '$1 == "append" { $1 = ""; print; exit }' "$M/boot/extlinux/extlinux.conf")"
    console="console=ttyAMA0,115200"
    args=(-M virt -cpu cortex-a72 -smp 4 -m 2048
          -drive "if=none,id=d,format=raw,file=$T/carte.img" -device virtio-blk-pci,drive=d
          -netdev "$NET" -device virtio-net-pci,netdev=n,romfile=
          -device virtio-gpu-pci -device virtio-keyboard-pci) ;;
  raspi3b)
    cp "$M/boot/firmware/kernel8.img" "$T/noyau"
    cp "$M/boot/firmware/initramfs8" "$T/initrd"
    cp "$M/boot/firmware/bcm2710-rpi-3-b.dtb" "$T/carte.dtb"
    ligne="$(sed 's/console=serial0,115200//' "$M/boot/firmware/cmdline.txt")"
    # Port série « PL011 » : ttyAMA1 dans le device tree du 3B.
    console="earlycon=pl011,mmio32,0x3f201000 console=ttyAMA1,115200"
    args=(-M raspi3b -smp 4 -m 1024 -dtb "$T/carte.dtb"
          -drive "if=sd,format=raw,file=$T/carte.img"
          -netdev "$NET" -device usb-net,netdev=n -device usb-kbd) ;;
  *) echo "machine inconnue : $MACHINE" >&2; exit 2 ;;
esac
umount "$M/boot/firmware"; umount "$M"

echo "== démarrage de $(basename "$IMAGE") sur $MACHINE (émulation, plusieurs minutes)"
qemu-system-aarch64 "${args[@]}" -display none -no-reboot \
  -kernel "$T/noyau" -initrd "$T/initrd" -append "$ligne $console" \
  -object "filter-dump,id=f,netdev=n,file=$T/reseau.pcap" \
  -serial "file:$J/console.txt" -monitor "unix:$T/moniteur,server,nowait" 2> "$J/qemu.txt" &
QEMU_PID=$!

# --- contrôles de la Station neuve : début ---
accueil_local() {
  local code
  # La racine redirige vers l’Accueil. Le code final et le contenu doivent correspondre.
  code="$(curl -sSL --noproxy '*' -m 20 -o "$J/page.html" -w '%{http_code}' http://127.0.0.1:18080/ 2>/dev/null)" || return 1
  [ "$code" = 200 ] && grep -Fq 'src="accueil.js"' "$J/page.html"
}
lecture_locale() {
  local code
  code="$(curl -sS --noproxy '*' -m 60 -o /dev/null -w '%{http_code}' "http://127.0.0.1:18080/api/$1")" || return 1
  [ "$code" = 200 ]
}
liste_visible() {
  python3 -I -c 'import json,sys
with open(sys.argv[1], encoding="utf-8") as f:
    sys.exit(json.load(f).get("masque") is not False)' "$M/etc/rtkc-station/demarrage.json"
}
adresse_ecran() { grep -Fq "http://rtkc-station.local:8080" "$J/ecran.txt"; }
interface_prete() { journal -o cat -u rtkc-station | grep -F "interface sur http://" >/dev/null; }
# --- contrôles de la Station neuve : fin ---

debut=$SECONDS; page=0
while [ $((SECONDS - debut)) -lt "$DELAI" ] && kill -0 "$QEMU_PID" 2>/dev/null; do
  if accueil_local; then page=1; break; fi
  sleep 5
done
echo "   page demandée pendant $((SECONDS - debut)) s"
si '[ $page = 1 ]' "Accueil de la Station servi sans connexion sur le port 8080"
if [ "$page" = 1 ]; then
  for route in status vigie settings; do
    si 'lecture_locale "$route"' "/api/$route répond sans connexion en local"
  done
fi

# Connexions avec les identifiants d'origine, dès ce premier démarrage.
moniteur() { python3 -I -c 'import socket,sys,time
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.sendall(sys.argv[2].encode() + b"\n"); time.sleep(2)' "$T/moniteur" "$1" 2>/dev/null; }
# shellcheck disable=SC2016  # développé quand ssh appelle ce script
printf '#!/bin/sh\nprintf "%%s\\n" "$MDP"\n' > "$T/repondre"; chmod 0700 "$T/repondre"
par_ssh() { # <compte> <mot de passe> <commande>
  MDP="$2" SSH_ASKPASS="$T/repondre" SSH_ASKPASS_REQUIRE=force ssh -F /dev/null -p 18022 -o ConnectTimeout=60 \
    -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o PubkeyAuthentication=no \
    -o NumberOfPasswordPrompts=1 "$1@127.0.0.1" "$3" < /dev/null 2>> "$J/ssh.txt"
}
taper() { # <touches de QEMU, nommées d'après un clavier américain>
  local k
  for k in "$@"; do moniteur "sendkey $k"; done
}
: > "$J/ssh.txt"
if [ $page = 1 ]; then
  for _ in $(seq 1 12); do
    qui="$(par_ssh "$COMPTE" "$MOT_DE_PASSE" 'id -un')"; [ -z "$qui" ] || break; sleep 10
  done
  si '[ "$qui" = "$COMPTE" ]' "SSH : $COMPTE se connecte avec le mot de passe de la fiche"
  si '[ "$(par_ssh "$COMPTE" "$MOT_DE_PASSE" "sudo -n true 2>/dev/null && echo libre; echo '"'$MOT_DE_PASSE'"' | sudo -S -p \"\" id -u")" = 0 ]' "sudo : permis, avec le mot de passe seulement"
  # L'écran se lit avant de s'y connecter : il n'est plus réaffiché une fois quelqu'un connecté, et
  # son texte est revu toutes les 15 s. Taille (« lignes colonnes »), puis texte de l'écran.
  for _ in $(seq 1 9); do
    par_ssh "$COMPTE" "$MOT_DE_PASSE" "echo '$MOT_DE_PASSE' | sudo -S -p '' sh -c 'stty -F /dev/tty1 size; cat /dev/vcs1'" \
      | { read -r _ colonnes; fold -w "${colonnes:-80}"; } > "$J/ecran.txt"
    if adresse_ecran; then break; fi
    sleep 10
  done
  si 'adresse_ecran' "écran de connexion : adresse de la page affichée"
  if ! adresse_ecran; then echo "   écran lu :"; sed 's/[[:space:]]*$//; /^$/d; s/^/   | /' "$J/ecran.txt"; fi
  # Au clavier : « basegnss », Entrée, « basegnss! », Entrée. Sur un clavier français, « a » est à la
  # place du « q » américain, « ! » à celle du « / ».
  # Le clavier USB émulé peut perdre une touche : trois essais, chacun avec les bons identifiants, et
  # l'écran est montré après un essai manqué.
  tty=""
  for essai in 1 2 3; do
    taper b q s e g n s s ret; sleep 15; taper b q s e g n s s slash ret
    for _ in $(seq 1 6); do
      sleep 10; tty="$(par_ssh "$COMPTE" "$MOT_DE_PASSE" 'ps -t tty1 -o user=,comm=' | tr -s ' ')"
      if grep -qx "$COMPTE bash" <<< "$tty"; then break 2; fi
    done
    echo "   clavier, essai $essai manqué ; sur l'écran : $(tr '\n' ';' <<< "$tty")"
    par_ssh "$COMPTE" "$MOT_DE_PASSE" "echo '$MOT_DE_PASSE' | sudo -S -p '' sh -c 'stty -F /dev/tty1 size; cat /dev/vcs1'" \
      | { read -r _ colonnes; fold -w "${colonnes:-80}"; } | sed 's/[[:space:]]*$//; /^$/d; s/^/   | /'
    taper ret; sleep 5; taper ret; sleep 10   # retour à une demande de connexion vide
  done
  si 'grep -qx "$COMPTE bash" <<< "$tty"' "écran et clavier : $COMPTE se connecte avec le mot de passe de la fiche"
  if [ "$MACHINE" = virt ]; then moniteur "screendump $(readlink -f "$J")/ecran.ppm"; fi
  refuse() { ! par_ssh "$1" "$2" true && tail -n 1 "$J/ssh.txt" | grep -q "Permission denied"; }
  si 'refuse root "$MOT_DE_PASSE"' "SSH : root refusé"
  sleep 20   # sshd fait patienter une adresse après un refus
  si 'refuse "$COMPTE" autre-mot-de-passe' "SSH : mauvais mot de passe refusé"
fi
# Fin du démarrage et journal écrit sur la carte (toutes les 30 s), puis arrêt.
sleep 60
if [ "$MACHINE" = virt ]; then
  moniteur system_powerdown          # bouton d'arrêt : arrêt propre
  for _ in $(seq 1 60); do kill -0 "$QEMU_PID" 2>/dev/null || break; sleep 5; done
  si '! kill -0 "$QEMU_PID" 2>/dev/null' "arrêt propre"
fi
kill "$QEMU_PID" 2>/dev/null; wait "$QEMU_PID" 2>/dev/null; QEMU_PID=""

# Carte relue éteinte.
monter rw || { echo "[ÉCHEC] carte illisible après le démarrage"; exit 1; }
journal() { journalctl -D "$M/var/log/journal" --no-pager "$@"; }
journal -o short-monotonic > "$J/journal.txt" 2>&1
si 'grep -q "Reached target multi-user.target" "$J/journal.txt"' "démarrage terminé (multi-user.target)"
# Après l'appui sur le bouton d'arrêt, systemd coupe une tâche en cours (« signal ») : c'est l'arrêt
# demandé, pas un défaut. Tout autre échec compte, arrêt compris.
echecs="$(awk '/systemd-logind.*Power key pressed/ { arret = 1 }
  arret && /Failed with result .signal./ { next }
  /systemd\[1\]: .*(Failed to start|Failed with result|Failed to mount|Dependency failed)/' "$J/journal.txt")"
si '[ -z "$echecs" ]' "aucun service en échec${echecs:+ :
$echecs}"
si 'journal -o cat UNIT=rtkc-pare-feu.service | grep -q "^Finished"' "pare-feu chargé"
si 'interface_prete' "interface de la Station prête"
si 'liste_visible' "liste « Pour commencer » visible au premier démarrage"
si '[ "$(df --output=size -BM "$M" | tail -n 1 | tr -dc 0-9)" -gt 6500 ]' "carte agrandie au premier démarrage"
si '[ -s "$M/etc/ssh/ssh_host_ed25519_key" ] && [ -s "$M/etc/machine-id" ]' "clés SSH et identifiant tirés par cette carte"
si 'python3 -I -c "import sys; sys.exit(b\"\x0crtkc-station\x05local\" not in open(sys.argv[1], \"rb\").read())" "$T/reseau.pcap"' "nom rtkc-station.local annoncé sur le réseau"
echo "== $ECHECS échec(s) ; journaux : $J"
[ "$ECHECS" = 0 ]

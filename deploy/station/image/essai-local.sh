#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# RTKC Station, image système : essai de tout ce qui ne demande ni Debian arm64 ni vraie carte.
#
#   sudo essai-local.sh <paquet rtkc-station-c-….tar.gz de cette machine> <rtkc-pare-feu>
#
# <rtkc-pare-feu> : l'outil du pare-feu (deploy/pare-feu du dépôt du hub), à la révision écrite dans
# deploy/station/install.sh ; son empreinte est vérifiée ici. Aucun téléchargement.
#
# Rien n'est écrit dans la machine d'essai : tout va dans des couches jetables (overlayfs) posées
# sur « / ». Étapes : lecture de rtkc-station.txt ; installation par install.sh --image, réglages,
# nettoyage et verifier-image.sh ; la Station installée sert son assistant sur 127.0.0.1 ; premier
# démarrage avec et sans clé ; contre-épreuves (chaque défaut glissé dans l'image doit être vu).
# shellcheck disable=SC2034,SC2016  # contrôles : chaînes passées à eval
set -uo pipefail
ICI="$(cd "$(dirname "$0")" && pwd)"
DEPOT="$(cd "$ICI/../../.." && pwd)"
PAQUET="$(readlink -f "${1:?paquet de la Station pour cette machine}")"
PARE_FEU="$(readlink -f "${2:?outil rtkc-pare-feu}")"
# shellcheck source=deploy/station/image/commun.sh
. "$ICI/commun.sh"
[ "$(id -u)" = 0 ] || mourir "root nécessaire (overlayfs, chroot)"
echo "$(sed -n 's/^FW_SHA256=//p' "$DEPOT/deploy/station/install.sh")  $PARE_FEU" | sha256sum -c --quiet || mourir "outil du pare-feu inattendu"
T="$(mktemp -d)"

ECHECS=0; CONTROLES=0
si() { CONTROLES=$((CONTROLES + 1)); if eval "$1"; then printf '[OK] %s\n' "$2"; else ECHECS=$((ECHECS + 1)); printf '[ÉCHEC] %s\n' "$2"; fi; }

# --- 1. Lecture de rtkc-station.txt ----------------------------------------------------------
PD="$ICI/fichiers/usr/local/libexec/rtkc/image-premier-demarrage.sh"
lire() { printf '%b' "$1" > "$T/txt"; bash "$PD" --lire "$T/txt" 2>>"$T/lire.err"; }
ssh-keygen -q -t ed25519 -N '' -C essai -f "$T/cle"
CLE="$(cat "$T/cle.pub")"
si 'lire "cle_ssh=$CLE\n" | grep -qx "cle_ssh=oui"' "lecture : clé seule"
si 'lire "\xef\xbb\xbfcle_ssh=$CLE\r\nnom_machine=base-nord\r\n" | grep -qx "nom_machine=base-nord"' "lecture : fichier écrit sous Windows"
si 'lire "nom_machine=base-nord\n" | grep -qx "cle_ssh="' "lecture : nom de la machine seul"
refus() { si '! lire "$1" >/dev/null' "lecture : $2"; }
refus "mot_de_passe=secret123\ncle_ssh=$CLE\n" "mot de passe refusé"
refus "utilisateur=root\ncle_ssh=$CLE\n" "autre compte refusé"
refus "cle_ssh=\n" "sans clé ni nom de machine : refusé"
refus "cle_ssh=ssh-ed25519 pas;une;cle\n" "clé mal formée refusée"
refus "cle_ssh=ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIGq3 x\n" "clé tronquée refusée"
refus "cle_ssh=command=\"x\" $CLE\n" "clé précédée d'options refusée"
refus "cle_ssh=$CLE\nnom_machine=-x\n" "nom de machine invalide refusé"
cp "$ICI/fichiers/boot/firmware/rtkc-station.txt.exemple" "$T/exemple"
si '! bash "$PD" --lire "$T/exemple" >/dev/null 2>&1' "lecture : modèle laissé tel quel : rien ne change"

# --- 2. Étapes communes sur une couche jetable ------------------------------------------------
COUCHES=(); SP=""
fin() {
  local c
  if [ -n "$SP" ]; then kill "$SP" 2>/dev/null; fi
  for c in "${COUCHES[@]}"; do demonter_chroot "$c"; umount "$c" 2>/dev/null || umount -l "$c"; done
  if [ "${GARDER:-0}" = 1 ]; then echo "journaux : $T"; else rm -rf "$T"; fi
}
trap fin EXIT
couche() { # <nom> <dessous> [dossiers cachés…] : point de montage dans $M
  local nom="$1" bas="$2" d; shift 2
  mkdir -p "$T/$nom/haut" "$T/$nom/w" "$T/$nom/m"
  for d in "$@"; do
    [ -d "$bas/$d" ] || continue
    mkdir -p "$T/$nom/haut/$d"
    python3 -I -c 'import os,sys; os.setxattr(sys.argv[1], "trusted.overlay.opaque", b"y")' "$T/$nom/haut/$d"
  done
  mount -t overlay overlay -o "lowerdir=$bas,upperdir=$T/$nom/haut,workdir=$T/$nom/w" "$T/$nom/m" || mourir "overlayfs indisponible"
  COUCHES=("$T/$nom/m" "${COUCHES[@]}")
  M="$T/$nom/m"
}
# Ce que la machine d'essai a en plus d'une image est caché.
couche image / home root opt srv mnt media tmp var/tmp var/lib/docker var/lib/containerd var/cache var/log usr/local etc/ssl/private etc/sudoers.d
R="$M"
mkdir -p "$R"/usr/local/{bin,sbin}
sed -i '/NOPASSWD/d' "$R/etc/sudoers"   # droits propres à la machine d'essai
# Unités et compte des paquets Debian que la machine d'essai n'a pas forcément.
for u in ssh.service ssh.socket apt-daily.timer apt-daily-upgrade.timer systemd-resolved.service systemd-networkd.service systemd-timesyncd.service; do
  [ -e "$R/usr/lib/systemd/system/$u" ] || printf '[Service]\nExecStart=/bin/true\n[Install]\nWantedBy=multi-user.target\n' > "$R/usr/lib/systemd/system/$u"
done
[ -e "$R/usr/bin/unattended-upgrade" ] || install -m 0755 /bin/true "$R/usr/bin/unattended-upgrade"
rm -f "$R"/etc/systemd/system/*.wants/{ssh.s*,apt-daily*,getty*} "$R/etc/ssh/sshd_config.d/"*

monter_chroot "$R"
( set -e; installer_station "$R" "$PAQUET" "$DEPOT/deploy/station/install.sh" "$PARE_FEU" ) > "$T/installation.log" 2>&1
rc=$?
si '[ $rc = 0 ] && grep -q "Image système : Station installée et activée" "$T/installation.log"' "install.sh --image dans l'arborescence"
si '! grep -qi "téléchargement" "$T/installation.log"' "install.sh --image : aucun téléchargement de la Station"
( set -e; installer_station "$R" "$PAQUET" "$DEPOT/deploy/station/install.sh" "$PARE_FEU" ) > "$T/seconde.log" 2>&1
rc=$?
si '[ $rc != 0 ] && grep -q "déjà installée" "$T/seconde.log"' "install.sh --image refusé sur une Station déjà installée"
rm -rf "$R/tmp/rtkc-paquet"
( set -e; reglages "$R" "$ICI" ) > "$T/reglages.log" 2>&1
rc=$?
si '[ $rc = 0 ] && [ -s "$R/etc/rtkc/pare-feu.nft" ]' "réglages, règles du pare-feu acceptées par nft"
nettoyer "$R" > "$T/nettoyage.log" 2>&1
demonter_chroot "$R"
[ "$ECHECS" = 0 ] || tail -n 20 "$T/installation.log" "$T/reglages.log"
# Comptes de la machine d'essai (pas ceux de l'image) : ignorés par le contrôle.
HOTE="$(awk -F: '$3 >= 1000 && $3 < 60000 { printf "%s,", $1 }' /etc/passwd)"
controler() { DEBIAN_SUITE="$(. /etc/os-release; echo "$VERSION_CODENAME")" bash "$ICI/verifier-image.sh" --racine "$1" --ignorer-comptes "${HOTE:-,}"; }
controler "$R" > "$T/controle.log" 2>&1
rc=$?
sed 's/^/    /' "$T/controle.log"
si '[ $rc = 0 ]' "verifier-image.sh : arborescence installée conforme"

# --- 3. La Station installée sert son assistant ------------------------------------------------
couche marche "$R"; RM="$M"
monter_chroot "$RM"
env -u TMPDIR chroot "$RM" runuser -u rtkc -- env STATION_CONFIG=/etc/rtkc-station/station.toml \
  STATION_BASE_DIR=/var/lib/rtkc-station STATION_LISTEN=127.0.0.1:25391 /usr/local/bin/rtkc-station > "$T/station.log" 2>&1 &
SP=$!
for _ in $(seq 1 30); do
  if curl -fsSL --noproxy '*' -m 5 -o "$T/page.html" http://127.0.0.1:25391/ 2>/dev/null; then break; fi
  sleep 1
done
si 'grep -qi "<title>.*mise en route" "$T/page.html"' "Station de l'image : page de l'assistant servie"
entree() { curl -s --noproxy '*' -m 30 -o /dev/null -w '%{http_code}' -H 'Content-Type: application/json' -d "{\"password\":\"$1\"}" http://127.0.0.1:25391/api/login; }
si '[ "$(entree admin)" = 200 ]' "Station de l'image : le mot de passe d'origine « admin » ouvre l'assistant"
si '[ "$(entree autre-mot-de-passe)" = 401 ]' "Station de l'image : mauvais mot de passe refusé"
si '[ "$(curl -s --noproxy "*" -o /dev/null -w "%{http_code}" http://127.0.0.1:25391/api/setup/ports)" = 401 ]' "Station de l'image : sans connexion, l'assistant refuse"
kill "$SP" 2>/dev/null; wait "$SP" 2>/dev/null; SP=""
demonter_chroot "$RM"

# --- 4. Premier démarrage ----------------------------------------------------------------------
premier() { env -u TMPDIR unshare --uts chroot "$R2" /usr/local/libexec/rtkc/image-premier-demarrage.sh >> "$T/premier.log" 2>&1; }
couche premier "$R"; R2="$M"
monter_chroot "$R2"
install -d "$R2/var/lib/rtkc-image"; : > "$R2/var/lib/rtkc-image/premier-demarrage-fait"   # pas d'agrandissement ici
premier
rc=$?
si '[ $rc = 0 ] && [ ! -e "$R2/home/basegnss/.ssh" ]' "premier démarrage sans fichier : rien ne change"
ombre="$(grep "^basegnss:" "$R2/etc/shadow")"
printf 'cle_ssh=%s\nnom_machine=base-nord\n' "$CLE" > "$R2/boot/firmware/rtkc-station.txt"
premier
cles="$R2/home/basegnss/.ssh/authorized_keys"
si '[ "$(cat "$cles")" = "$CLE" ] && [ "$(stat -c "%a %u" "$cles")" = "600 $(awk -F: "\$1 == \"basegnss\" { print \$3 }" "$R2/etc/passwd")" ]' "premier démarrage avec clé : posée pour basegnss"
si '[ "$(grep "^basegnss:" "$R2/etc/shadow")" = "$ombre" ] && [ -z "$(ls -A "$R2/etc/sudoers.d")" ]' "premier démarrage avec clé : mot de passe et sudo inchangés"
si '[ ! -e "$R2/boot/firmware/rtkc-station.txt" ]' "premier démarrage avec clé : fichier effacé"
si '[ "$(cat "$R2/etc/hostname")" = base-nord ] && grep -q base-nord "$R2/etc/hosts"' "premier démarrage : nom de la machine"
printf 'mot_de_passe=secret123\n' > "$R2/boot/firmware/rtkc-station.txt"
premier
si '[ ! -e "$R2/boot/firmware/rtkc-station.txt" ] && grep -q "jamais de mot de passe" "$T/premier.log"' "premier démarrage, fichier refusé : effacé aussi"
demonter_chroot "$R2"
si '! controler "$R2" > "$T/controle-premier.log" 2>&1 && grep -q "ÉCHEC.*aucune clé SSH autorisée" "$T/controle-premier.log"' "une carte déjà démarrée n'est pas acceptée comme image"

# --- 5. Contre-épreuves ------------------------------------------------------------------------
n=0
contre() { # <contrôle attendu en échec> <commande qui abîme l'image, dans $X>
  n=$((n + 1)); attendu="$1"
  couche "defaut$n" "$R"; X="$M"
  eval "$2"
  controler "$X" > "$T/defaut$n.log" 2>&1
  si 'grep -q "^\[ÉCHEC\] $attendu" "$T/defaut$n.log"' "contre-épreuve : $1"
}
contre "un seul compte ouvert" 'sed -i "s#^root:[^:]*:#root:\$6\$x\$abcdefgh:#" "$X/etc/shadow"'
contre "un seul compte ouvert" 'sed -i "s#^daemon:[^:]*:#daemon::#" "$X/etc/shadow"'
contre "aucun autre compte de personne" 'echo "paul:x:1999:1999::/home/paul:/bin/bash" >> "$X/etc/passwd"'
contre "basegnss : mot de passe de la fiche" 'usermod -R "$X" -p "$(openssl passwd -6 autre)" basegnss'
contre "basegnss : mot de passe non expiré" 'chage -R "$X" -d 0 basegnss'
contre "basegnss : sudo, journal et ports série" 'sed -i "s/^\(systemd-journal:.*[:,]\)basegnss/\1/" "$X/etc/group"'
contre "sudo demande toujours le mot de passe" 'echo "basegnss ALL=(ALL) NOPASSWD: ALL" > "$X/etc/sudoers.d/x"'
contre "service allumé : ssh.service" 'rm -f "$X"/etc/systemd/system/*.wants/ssh.service'
contre "service allumé : getty@tty1.service" 'rm -f "$X"/etc/systemd/system/*.wants/getty@tty1.service'
contre "pare-feu : SSH ouvert au réseau local" 'sed -i "s/ip saddr @lan4 tcp dport { 22 }/tcp dport { 22 }/" "$X/etc/rtkc/pare-feu.nft"'
contre "correctifs de Debian automatiques" 'sed -i "/Periodic::Unattended-Upgrade/s/1/0/" "$X/etc/apt/apt.conf.d/52rtkc"'
contre "correctifs : ni redémarrage ni noyau" 'sed -i "/Package-Blacklist/d" "$X/etc/apt/apt.conf.d/52rtkc"'
contre "SSH : root refusé" 'printf "PermitRootLogin yes\n" > "$X/etc/ssh/sshd_config.d/01-x.conf"'
contre "SSH : mot de passe accepté" 'printf "PasswordAuthentication no\n" > "$X/etc/ssh/sshd_config.d/05-x.conf"'
contre "SSH : trois essais" 'printf "MaxAuthTries 6\n" > "$X/etc/ssh/sshd_config.d/05-x.conf"'
contre "aucune clé d.hôte SSH" 'echo x > "$X/etc/ssh/ssh_host_ed25519_key"'
contre "aucune clé SSH autorisée" 'mkdir -p "$X/root/.ssh"; echo "$CLE" > "$X/root/.ssh/authorized_keys"'
contre "identifiant de machine vide" 'echo 0123456789abcdef0123456789abcdef > "$X/etc/machine-id"'
contre "service allumé : rtkc-station.service" 'rm -f "$X"/etc/systemd/system/*.wants/rtkc-station.service'
contre "service allumé : rtkc-pare-feu.service" 'rm -f "$X"/etc/systemd/system/*.wants/rtkc-pare-feu.service'
contre "nom rtkc-station.local annoncé" 'rm -f "$X/etc/systemd/resolved.conf.d/50-rtkc.conf"'
contre "aucune adresse IPv6 publique" 'sed -i "s/^IPv6AcceptRA=no/IPv6AcceptRA=yes/" "$X/etc/systemd/network/20-filaire.network"'
contre "journal gardé sur la carte" 'sed -i "s/^Storage=persistent/Storage=volatile/" "$X/etc/systemd/journald.conf.d/50-rtkc.conf"'
contre "pare-feu : tout ce qui entre est refusé" 'sed -i "s/policy drop/policy accept/" "$X/etc/rtkc/pare-feu.nft"'
contre "Station sans configuration" 'printf "version = 1\n" > "$X/etc/rtkc-station/station.toml"'
contre "aucun secret ni donnée" 'echo motdepasse > "$X/etc/rtkc-station/secrets/ntrip_a"'
contre "liste des antennes de l.IGS éteinte" 'sed -i "s/^telechargement = false/telechargement = true/" "$X/etc/rtkc-station/antennes.toml"'
contre "aucune clé privée" 'printf -- "-----BEGIN OPENSSH %s-----\nx\n" "PRIVATE KEY" > "$X/etc/cle-oubliee"'
contre "aucun fichier modifiable par tous" 'echo x > "$X/etc/ouvert"; chmod 0666 "$X/etc/ouvert"'
contre "rtkc-station.txt absent" 'echo "cle_ssh=x" > "$X/boot/firmware/rtkc-station.txt"'

echo "== essai local de l'image : $CONTROLES contrôles, $ECHECS échec(s) (GARDER=1 garde les journaux)"
[ "$ECHECS" = 0 ]

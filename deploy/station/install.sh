#!/usr/bin/env bash
# Installation de Station de RTK Community sur une machine Linux avec systemd (Raspberry Pi OS, Debian,
# Ubuntu, Armbian, Fedora…), en remplacement éventuel de RTKBase. Idempotent.
#
#   curl -fsSLO https://github.com/rtk-community/rtkc-station/raw/main/deploy/station/install.sh
#   less install.sh                       # le lire avant de le lancer
#   sudo bash install.sh                  # installation neuve : Accueil sur http://<machine>:8080
#   sudo bash install.sh --replace-rtkbase   # reprend la configuration de RTKBase, puis la remplace
#   sudo bash install.sh --rollback          # revient à RTKBase (services remis comme avant)
#   sudo bash install.sh --uninstall [--purge]
#
# Options :
#   --edition station|master   ancienne option, acceptée pour les scripts existants et sans utilité
#                              pour une installation neuve : il n'y a qu'une Station, avec toutes
#                              ses fonctions. « master » garde seulement l'ancien nom du programme ;
#                              une réinstallation garde le nom déjà en place
#   --version X.Y.Z            version publiée à installer, étiquette « vX.Y.Z » du dépôt (défaut : la
#                              dernière version définitive ; une candidate : --version X.Y.Z-rc.N) ; sa signature
#                              est vérifiée avant toute installation (voir plus bas). Sans cette
#                              option, une Station déjà installée ne recule jamais : une « dernière
#                              version » antérieure à celle en place est refusée. Dans tous les cas,
#                              une version antérieure à VERSION_MINIMALE (écrite dans ce script) l'est aussi
#   --verifier <archive>       ne fait que vérifier un paquet publié déjà téléchargé, sans rien
#                              installer et sans sudo : signature de SHA256SUMS (SHA256SUMS.sig),
#                              puis empreinte de l'archive ; les trois fichiers dans le même dossier
#   --binary <fichier>         programme déjà sur la machine (hors ligne) : construit sur place, ou
#                              sorti d'un paquet que VOUS avez vérifié avant (--verifier). Seule
#                              dérogation : avec --binary, ce script ne vérifie ni signature ni
#                              empreinte
#   --from-source              construit la Station C depuis les sources (compilateur C23 : gcc 14
#                              ou clang 18, make, libevent, OpenSSL, zlib ; proposés par apt s'ils
#                              manquent ; quelques minutes sur un Raspberry Pi)
#   --device <chemin>          récepteur principal (défaut : /dev/serial/by-id/… retrouvé d'après
#                              RTKBase) ; <identité>=<chemin> pour un autre récepteur du fork
#                              multi-récepteurs (répétable)
#   --settings <fichier>       avec --replace-rtkbase, choisir le settings.conf de RTKBase
#                              (fichier ordinaire de 4 Mio au plus, sans lien)
#   --rtcm-ready <identités>   récepteurs passés en sortie RTCM 3 par profil (main,usb_…, ou all)
#   --listen <ip:port>         interface de la station (défaut 0.0.0.0:8080) ; avec
#                              --replace-rtkbase, écrite dans la configuration reprise
#   --yes                      sans question (pour un déploiement en série)
#   --sans-pare-feu            ne pose pas le pare-feu de la machine (posé par défaut : tout ce
#                              qui entre est refusé sauf SSH, l'interface et les sorties locales
#                              depuis le réseau local ; retour automatique en 2 min sans
#                              confirmation, sauf s'il est déjà en service : il reste, sans
#                              question ; « sudo rtkc-pare-feu etat » dit ce qui est ouvert)
#   --force                    reprise même si le récepteur de RTKBase n'envoie pas encore du RTCM 3
#   --sans-reprise             copie renommée seulement : une Station d'avant le renommage trouvée
#                              ici n'est PAS reprise (ni arrêtée, ni renommée, ni touchée) ;
#                              installation neuve à côté, configuration déjà posée par la voie A
#                              (c_port/station-paquet/voie-a/voie-a.sh installer-neuf, qui l'a
#                              arrêtée et désactivée avant). Refus, sans rien changer, si
#                              l'ancienne est encore active ou activée, ou si un nom de la nouvelle
#                              unité est un alias de l'ancienne
#   --sans-pride               installation neuve : ne pas installer PRIDE PPP-AR (second avis sur la
#                              position calculée, pris chez son éditeur sur GitHub ; système 64 bits,
#                              500 Mo libres) ; il reste installable depuis la page
#   --antennes-igs [oui|non]   liste des antennes de l'IGS : téléchargement du fichier d'antennes
#                              (igs20.atx) par la Station ; sans cette option, l'installateur le
#                              demande (défaut : non, aucun contact extérieur) ; avec --yes : non.
#                              Réglage gardé dans /etc/rtkc-station/antennes.toml (Station C)
#   --antennes-adresse <url>   adresse du fichier d'antennes (http:// ou https://, défaut
#                              https://files.igs.org/pub/station/general/igs20.atx)
#   --image                    réservé à la construction d'une image système (chroot de
#                              deploy/station/image/construire.sh), avec --binary : installation
#                              neuve, sans question ; services activés mais jamais démarrés ici,
#                              pare-feu posé sans être appliqué
#
# Ce que fait le script, sans rien télécharger d'autre que la station elle-même (rien du tout avec
# --binary) :
#   1. vérifications : root, systemd, architecture, heure synchronisée ;
#   2. binaire statique (musl) de la version publiée : signature Ed25519 de SHA256SUMS vérifiée
#      avec la clé de publication écrite dans ce script (CLE_PUBLICATION), puis empreinte SHA-256
#      du paquet ; signature absente ou fausse : arrêt, rien n'est installé (openssl 3 requis) ;
#   3. compte système « rtkc » (groupes dialout et systemd-journal, ce dernier en lecture des journaux), /etc/rtkc-station, /var/lib/rtkc-station ;
#   4. service systemd durci (rtkc-station.service, nom court rtkc-station.service) et
#      commande rtkc-station (lien vers le programme installé) ;
#   5. avec --replace-rtkbase : configuration reprise de settings.conf, contrôlée AVANT d'arrêter
#      RTKBase ; services RTKBase arrêtés et désactivés (pas désinstallés) ; si la station ne
#      reçoit pas le récepteur dans les 60 s, ou si le script s'arrête avant, retour automatique à
#      RTKBase. Une fois RTKBase remplacé, une seconde reprise est refusée sans rien changer : la
#      mise à jour de la Station se fait sans --replace-rtkbase.
set -euo pipefail

# Renommage rtkc (docs/renommage-rtkc.md) : RTKC_RELEASES_URL et RTKC_SOURCE_URL d'abord, anciens
# noms RTKC_* acceptés avec un avertissement.
for ancien in RTKC_RELEASES_URL RTKC_SOURCE_URL; do
  nouveau="RTKC_${ancien#RTKC_}"
  if [ -z "${!nouveau+x}" ] && [ -n "${!ancien+x}" ]; then
    echo "avertissement : $ancien lue sous son ancien nom ; renommez-la $nouveau (l'ancien nom sera retiré)" >&2
  fi
done
REPO_URL="${RTKC_RELEASES_URL:-${RTKC_RELEASES_URL:-https://github.com/rtk-community/rtkc-station/releases}}"
SRC_URL="${RTKC_SOURCE_URL:-${RTKC_SOURCE_URL:-https://github.com/rtk-community/rtkc-station.git}}"
ETC=/etc/rtkc-station
VAR=/var/lib/rtkc-station
UNIT=/etc/systemd/system/rtkc-station.service
STATE_DIR=/var/lib/rtkc-station-rtkbase
STATE="$STATE_DIR/services.before"
RENDU="$STATE_DIR/rendu"   # posé quand le retour à RTKBase a relancé tout le relevé
OS_STATUS=/var/lib/rtkc-station-os
COMPTE=rtkc
LIBEXEC=/usr/local/libexec/rtkc
# Le fork multi-récepteurs ajoute les sorties C à F, le service des flux USB (qui tient les ports
# série) et l'analyse en direct.
RTKBASE_UNITS="str2str_tcp str2str_ntrip_A str2str_ntrip_B str2str_ntrip_C str2str_ntrip_D str2str_ntrip_E str2str_ntrip_F str2str_local_ntrip_caster str2str_rtcm_svr str2str_rtcm_serial str2str_file rtkbase_receiver_streams rtkbase_analysis rtkbase_raw2nmea rtkbase_gnss_web_proxy rtkbase_archive.timer rtkbase_web"

say()  { printf '\033[1;36m==> %s\033[0m\n' "$*"; }
warn() { printf '\033[1;33m!!  %s\033[0m\n' "$*" >&2; }
die()  { printf '\033[1;31mxx  %s\033[0m\n' "$*" >&2; exit 1; }
# Chaque version s'installe avec son propre script : commandes à copier pour la version $1. Celui de la
# 1.0.0-rc.1 n'installe pas en ligne : la 1.0.0-rc.2 est donnée à sa place.
commandes_version() {
  if [ "$1" = 1.0.0-rc.1 ]; then set -- 1.0.0-rc.2; fi
  printf '  curl -fsSLO https://github.com/rtk-community/rtkc-station/raw/v%s/deploy/station/install.sh\n  sudo bash install.sh --version %s' "$1" "$1"
}

# --- signature de publication : début ---
# Clé publique de publication (Ed25519) : la ligne de deploy/station/cle-publication.pub du dépôt.
# Elle est écrite ICI, dans le script, et n'est jamais téléchargée avec le paquet : un paquet, son
# SHA256SUMS et sa signature viennent du même endroit, la clé non. Vide tant que la clé de
# publication n'existe pas : aucun paquet publié n'est alors accepté. Ce bloc est le même dans les
# trois scripts qui vérifient un paquet publié (deploy/station/install.sh, deploy/station/
# mettre-a-jour.sh, c_port/station-paquet/mettre-a-jour.sh) : « tools/signature_publication.py
# depot » le contrôle, deploy/station/test-signature-paquet.py l'essaie.
CLE_PUBLICATION="ed25519:TLGx94ZQeCJB8BQjmCJmFZVITLA/xBTSfpEp6g6Sc8U="
# Version minimale acceptée (plancher) : un paquet publié d'une version antérieure est refusé, même
# bien signé. Une signature dit qu'un paquet vient du projet, pas qu'il est encore bon : sans
# plancher, celui qui tient la page des versions sans la clé privée pourrait proposer une ancienne
# version signée dont un défaut est connu. Vide : pas de plancher. À relever, dans les trois
# scripts à la fois, à chaque version qui corrige un défaut de sécurité (docs/publication.md § 8).
VERSION_MINIMALE=""

# version_rang <version> : écrit « X Y Z F N » pour « X.Y.Z » (F=1, N=0) ou « X.Y.Z-rc.N » (F=0),
# les seules formes d'une version publiée (docs/publication.md § 3). Sinon code 1.
version_rang() {
  [[ "$1" =~ ^(0|[1-9][0-9]{0,8})\.(0|[1-9][0-9]{0,8})\.(0|[1-9][0-9]{0,8})(-rc\.([1-9][0-9]{0,8}))?$ ]] || return 1
  if [ -n "${BASH_REMATCH[4]}" ]; then
    echo "${BASH_REMATCH[1]} ${BASH_REMATCH[2]} ${BASH_REMATCH[3]} 0 ${BASH_REMATCH[5]}"
  else
    echo "${BASH_REMATCH[1]} ${BASH_REMATCH[2]} ${BASH_REMATCH[3]} 1 0"
  fi
}

# version_anterieure <a> <b> : 0 si a vient avant b (1.0.0-rc.9 < 1.0.0-rc.10 < 1.0.0 < 1.0.1),
# 1 si a est égale ou postérieure, 2 si l'une des deux n'a pas la forme d'une version publiée.
version_anterieure() {
  local ra rb i
  local -a a b
  ra="$(version_rang "$1")" || return 2
  rb="$(version_rang "$2")" || return 2
  read -r -a a <<< "$ra"
  read -r -a b <<< "$rb"
  for i in 0 1 2 3 4; do
    if [ "${a[i]}" -lt "${b[i]}" ]; then return 0; fi
    if [ "${a[i]}" -gt "${b[i]}" ]; then return 1; fi
  done
  return 1
}

# version_du_paquet <archive> : la version dans le nom « rtkc-station[-c]-<version>-<cible>.tar.gz »
# (vide si le nom n'a pas cette forme). Le nom est celui que SHA256SUMS, signé, porte.
version_du_paquet() {
  local v="${1%.tar.gz}"
  v="${v#rtkc-station-}"
  v="${v#c-}"
  case "$v" in
    *-aarch64-unknown-linux-musl) v="${v%-aarch64-unknown-linux-musl}" ;;
    *-armv7-unknown-linux-musleabihf) v="${v%-armv7-unknown-linux-musleabihf}" ;;
    *-x86_64-unknown-linux-musl) v="${v%-x86_64-unknown-linux-musl}" ;;
    *) v="" ;;
  esac
  printf '%s' "$v"
}

# signature_publiee <SHA256SUMS> <SHA256SUMS.sig> : 0 seulement si la signature (une ligne
# « ed25519:<base64 des 64 octets> », Ed25519 pur sur les octets du fichier) est celle de ce
# fichier par CLE_PUBLICATION. Sinon 1, la raison sur la sortie d'erreur.
signature_publiee() {
  local sums="$1" sig="$2" texte="" taille outil d rc=1
  if [ -z "$CLE_PUBLICATION" ]; then
    echo "ce script ne porte pas de clé de publication : aucun paquet publié ne peut être vérifié" >&2
    return 1
  fi
  if ! [[ "$CLE_PUBLICATION" =~ ^ed25519:[A-Za-z0-9+/]{43}=$ ]]; then
    echo "clé de publication du script mal formée" >&2
    return 1
  fi
  if ! command -v openssl >/dev/null; then
    echo "commande openssl absente : elle sert à vérifier la signature du paquet (sudo apt install openssl)" >&2
    return 1
  fi
  case "$(openssl version 2>/dev/null)" in
    "OpenSSL "[3-9].*|"OpenSSL "[1-9][0-9].*) ;;
    *) echo "OpenSSL 3 ou plus récent requis pour vérifier la signature (ici : $(openssl version 2>/dev/null || echo inconnu))" >&2
       return 1 ;;
  esac
  for outil in base64 mktemp wc; do
    command -v "$outil" >/dev/null || { echo "commande $outil absente" >&2; return 1; }
  done
  if [ ! -f "$sums" ] || [ ! -s "$sums" ]; then
    echo "SHA256SUMS absent ou vide" >&2
    return 1
  fi
  if [ ! -f "$sig" ]; then
    echo "signature absente (SHA256SUMS.sig) : paquet non signé" >&2
    return 1
  fi
  # Exactement une ligne de 96 caractères, avec ou sans fin de ligne.
  taille="$(wc -c < "$sig")"
  IFS= read -r texte < "$sig" || true
  if { [ "$taille" != 96 ] && [ "$taille" != 97 ]; } || ! [[ "$texte" =~ ^ed25519:[A-Za-z0-9+/]{86}==$ ]]; then
    echo "signature mal formée (SHA256SUMS.sig : une ligne « ed25519: » suivie de 64 octets en base64)" >&2
    return 1
  fi
  d="$(mktemp -d)" || return 1
  # Clé remise au format DER qu'attend openssl : en-tête fixe de 12 octets, puis les 32 octets.
  if printf '\060\052\060\005\006\003\053\145\160\003\041\000' > "$d/cle.der" \
     && printf '%s' "${CLE_PUBLICATION#ed25519:}" | base64 -d >> "$d/cle.der" 2>/dev/null \
     && [ "$(wc -c < "$d/cle.der")" = 44 ] \
     && printf '%s' "${texte#ed25519:}" | base64 -d > "$d/signature.bin" 2>/dev/null \
     && [ "$(wc -c < "$d/signature.bin")" = 64 ] \
     && [ "$(base64 -w 0 < "$d/signature.bin")" = "${texte#ed25519:}" ]; then
    if openssl pkeyutl -verify -pubin -inkey "$d/cle.der" -keyform DER -rawin -in "$sums" \
         -sigfile "$d/signature.bin" >/dev/null 2>&1; then
      rc=0
    else
      echo "signature fausse : SHA256SUMS n'a pas été signé par la clé de publication, ou il a été modifié" >&2
    fi
  else
    echo "clé de publication ou signature illisible" >&2
  fi
  rm -rf -- "$d"
  return "$rc"
}

# paquet_publie <dossier> <archive> : vérifie la signature de <dossier>/SHA256SUMS, PUIS
# l'empreinte de <dossier>/<archive> écrite dans SHA256SUMS (une ligne et une seule pour ce nom),
# PUIS que la version du paquet n'est pas antérieure à VERSION_MINIMALE.
# Rien n'est lu dans SHA256SUMS avant que sa signature soit vérifiée.
paquet_publie() {
  local dossier="$1" paquet="$2" attendue obtenue version rc
  signature_publiee "$dossier/SHA256SUMS" "$dossier/SHA256SUMS.sig" || return 1
  if [ ! -f "$dossier/$paquet" ]; then
    echo "archive absente : $dossier/$paquet" >&2
    return 1
  fi
  attendue="$(awk -v p="$paquet" '$2 == p || $2 == "*" p { print $1; n++ } END { if (n != 1) exit 1 }' "$dossier/SHA256SUMS")" || attendue=""
  if ! [[ "$attendue" =~ ^[0-9a-f]{64}$ ]]; then
    echo "$paquet : absent de SHA256SUMS, ou inscrit plusieurs fois" >&2
    return 1
  fi
  obtenue="$(sha256sum < "$dossier/$paquet" | cut -d' ' -f1)"
  if [ "$obtenue" != "$attendue" ]; then
    echo "empreinte SHA-256 fausse : $paquet n'est pas le fichier de cette version" >&2
    return 1
  fi
  if [ -n "$VERSION_MINIMALE" ]; then
    if ! version_rang "$VERSION_MINIMALE" >/dev/null; then
      echo "version minimale du script mal formée" >&2
      return 1
    fi
    version="$(version_du_paquet "$paquet")"
    rc=0
    version_anterieure "$version" "$VERSION_MINIMALE" || rc=$?
    if [ "$rc" = 0 ]; then
      echo "version $version antérieure à la version minimale acceptée par ce script ($VERSION_MINIMALE) : paquet authentique mais périmé, refusé" >&2
      return 1
    fi
    if [ "$rc" != 1 ]; then
      echo "$paquet : version illisible dans le nom du paquet, alors que ce script n'accepte rien avant $VERSION_MINIMALE" >&2
      return 1
    fi
  fi
  echo "signature de publication vérifiée (clé $CLE_PUBLICATION), empreinte de $paquet vérifiée"
}
# --- signature de publication : fin ---

ARCHIVE=""; EDITION=""; VERSION=""; BINARY=""; FROM_SOURCE=0; DEVICE=""; DEVICES=(); RTCM_READY=""; LISTEN="0.0.0.0:8080"
FICHIER_RTKBASE=""
YES=0; FORCE=0; ACTION=install; PURGE=0; ANT_IGS=""; ANT_ADRESSE=""; LISTEN_DONNE=0; SANS_REPRISE=0; IMAGE=0; NO_FW=0; SANS_PRIDE=0
while [ $# -gt 0 ]; do
  case "$1" in
    --edition) EDITION="${2:?}"; shift ;;
    --version) VERSION="${2:?}"; shift ;;
    --verifier) ACTION=verifier; ARCHIVE="${2:?}"; shift ;;
    --binary) BINARY="${2:?}"; shift ;;
    --from-source) FROM_SOURCE=1 ;;
    --device)
      case "${2:?}" in
        /*) DEVICE="$2" ;;
        *=*) DEVICES+=("$2") ;;
        *) die "--device : chemin /dev/… ou identité=chemin attendu" ;;
      esac
      shift ;;
    --rtcm-ready) RTCM_READY="${2:?}"; shift ;;
    --listen) LISTEN="${2:?}"; LISTEN_DONNE=1; shift ;;
    --yes|-y) YES=1 ;;
    --force) FORCE=1 ;;
    --sans-reprise) SANS_REPRISE=1 ;;
    --sans-pride) SANS_PRIDE=1 ;;
    --antennes-igs)
      case "${2:-}" in
        oui|non) ANT_IGS="$2"; shift ;;
        *) ANT_IGS=oui ;;
      esac ;;
    --antennes-adresse) ANT_ADRESSE="${2:?}"; shift ;;
    --sans-pare-feu) NO_FW=1 ;;
    --image) IMAGE=1; YES=1 ;;
    --replace-rtkbase) ACTION=replace ;;
    --settings) FICHIER_RTKBASE="${2:?}"; shift ;;
    --rollback) ACTION=rollback ;;
    --uninstall) ACTION=uninstall ;;
    --purge) PURGE=1 ;;
    -h|--help) sed -n '2,/^set -euo pipefail/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) die "option inconnue : $1 (--help)" ;;
  esac
  shift
done

if [ -n "$FICHIER_RTKBASE" ] && [ "$ACTION" != replace ]; then
  die "--settings demande --replace-rtkbase"
fi

# --verifier : contrôle d'un paquet publié déjà téléchargé. Rien n'est installé ni modifié.
if [ "$ACTION" = verifier ]; then
  [ -f "$ARCHIVE" ] || die "$ARCHIVE introuvable"
  paquet_publie "$(cd "$(dirname -- "$ARCHIVE")" && pwd)" "$(basename -- "$ARCHIVE")" \
    || die "paquet refusé : ne pas l'installer"
  exit 0
fi
# Réponses lues au clavier, même quand le script arrive par « curl … | sudo bash ».
TTY="${STATION_INSTALL_TTY:-/dev/tty}"

confirm() {
  [ "$YES" = 1 ] && return 0
  printf '%s [o/N] ' "$1"
  read -r r <"$TTY" || return 1
  case "$r" in o|O|oui|OUI|y|Y|yes) return 0 ;; *) return 1 ;; esac
}

# --- 0. Reprise d'une Station d'avant le renommage ---------------------------------------------
# Copie publiée (rtkc-station, tools/marque) lancée sur une Station d'avant le renommage : son
# service, son compte et ses dossiers portent encore l'ancien préfixe. Sans reprise, la copie
# installait une Station neuve à côté (configuration vide) et laissait l'ancienne en
# service : deux programmes sur le même récepteur et le même port, l'ancienne activée au démarrage.
# RTKC_ANCIEN_PREFIXE est un nom protégé de la marque (tools/marque/proteges.tsv), gardé tel quel
# dans la copie ; les anciens noms se construisent avec lui, jamais écrits en entier (la marque les
# rendrait égaux aux nouveaux). Dans le dépôt, anciens et nouveaux noms sont les mêmes : rien à
# reprendre (ancienne_station_presente est toujours faux).
# Reprise : unités sauvegardées (fichiers et liens), arrêtées et désactivées ; dossiers renommés
# (ni copie ni effacement) ; compte et groupe renommés (même numéro : chaque fichier garde son
# propriétaire) ; chemins des anciens dossiers réécrits dans les .toml de la configuration
# (originaux sauvegardés). Tant que la nouvelle Station ne répond pas, toute sortie du script remet
# l'ancienne en service, telle qu'elle était. Sauvegarde : $VAR-reprise/<date>.
RTKC_ANCIEN_PREFIXE=millipede
A_ETC="/etc/$RTKC_ANCIEN_PREFIXE-station"
A_VAR="/var/lib/$RTKC_ANCIEN_PREFIXE-station"
A_STATE_DIR="/var/lib/$RTKC_ANCIEN_PREFIXE-station-rtkbase"
A_OS_STATUS="/var/lib/$RTKC_ANCIEN_PREFIXE-station-os"
A_LIBEXEC="/usr/local/libexec/$RTKC_ANCIEN_PREFIXE"
A_COMPTE="$RTKC_ANCIEN_PREFIXE"
SYSTEMD_DIR=/etc/systemd/system
A_UNIT="$SYSTEMD_DIR/$RTKC_ANCIEN_PREFIXE-station.service"
REPRISE=0       # 1 : reprise commencée, nouvelle Station pas encore confirmée
REPRISE_RTKBASE=0   # 1 : RTKBase arrêté, Station pas encore confirmée (étapes 4 à 6)
SAUV=""
R_DEPLACES=()   # « ancien:nouveau » de chaque dossier renommé
R_ACTIVES=()    # unités actives avant la reprise
R_COMPTE=0      # 1 : compte renommé ; 2 : compte et groupe renommés

ancienne_station_presente() {
  [ "$A_ETC" != "$ETC" ] || return 1
  if [ -f "$A_UNIT" ] && [ ! -L "$A_UNIT" ]; then return 0; fi
  [ -d "$A_ETC" ] || [ -d "$A_VAR" ]
}

# Montages dans un dossier ou au-dessous : en cours, dans /etc/fstab, ou dans une unité .mount.
ancienne_station_montages() {
  local p=$1 f
  awk -v p="$p" '$2 == p || index($2, p "/") == 1 { print $2 }' /proc/self/mounts 2>/dev/null || true
  if [ -f /etc/fstab ]; then
    awk -v p="$p" '!/^[[:space:]]*#/ && ($2 == p || index($2, p "/") == 1) { print "fstab " $2 }' /etc/fstab || true
  fi
  for f in "$SYSTEMD_DIR"/*.mount; do
    if [ -f "$f" ] && grep -qE "^Where=$p(/|\$)" "$f"; then echo "$(basename -- "$f")"; fi
  done
}

ancienne_station_paires() {
  printf '%s\n' "$A_ETC:$ETC" "$A_VAR:$VAR" "$A_STATE_DIR:$STATE_DIR" "$A_OS_STATUS:$OS_STATUS"
}

# Avant tout changement : la reprise est possible, l'édition et l'adresse de l'interface de
# l'ancienne Station sont gardées. Un refus ici ne change rien.
ancienne_station_controler() {
  local a n f
  ancienne_station_presente || return 0
  if [ "${SANS_REPRISE:-0}" = 1 ]; then
    # Voie A : l'ancienne Station reste telle quelle (retour par son retour-arriere.sh) ; elle
    # doit déjà être arrêtée et désactivée (deux programmes sur les mêmes récepteurs sinon), et
    # aucune nouvelle unité ne doit être un alias d'une ancienne (elle serait écrite au travers).
    if systemctl is-active --quiet "$(basename -- "$A_UNIT")" 2>/dev/null \
       || systemctl is-enabled --quiet "$(basename -- "$A_UNIT")" 2>/dev/null; then
      die "--sans-reprise : l'ancienne Station ($(basename -- "$A_UNIT")) est encore active ou activée ; rien n'a changé"
    fi
    for f in "$SYSTEMD_DIR"/rtkc-station*; do
      if [ -L "$f" ] && case "$(readlink -- "$f")" in *"$RTKC_ANCIEN_PREFIXE-station"*) true ;; *) false ;; esac; then
        die "--sans-reprise : $f est un alias de l'ancienne Station ; rien n'a changé (à régler à la main)"
      fi
    done
    say "--sans-reprise : Station d'avant le renommage laissée telle quelle ($A_ETC, $A_VAR, compte $A_COMPTE) ; installation neuve à côté"
    return 0
  fi
  say "Station d'avant le renommage trouvée ($A_ETC, $A_VAR, $(basename -- "$A_UNIT")) : elle sera reprise"
  while IFS= read -r a; do
    n=${a#*:}; a=${a%%:*}
    if [ ! -e "$a" ] && [ ! -L "$a" ]; then continue; fi
    if [ -L "$a" ] || [ ! -d "$a" ]; then die "reprise impossible : $a n'est pas un dossier ordinaire ; rien n'a changé"; fi
    # Renommage sur place seulement : pas de disque monté dans l'ancien dossier ni prévu au
    # démarrage (fstab, unité .mount : au démarrage suivant, le montage viserait un dossier qui
    # n'existe plus), et même disque que le nouveau (sinon mv copierait tout).
    if [ -n "$(ancienne_station_montages "$a")" ]; then
      die "reprise impossible : un disque est monté (ou prévu au démarrage) dans $a : $(ancienne_station_montages "$a" | tr '\n' ' '); rien n'a changé (à régler à la main)"
    fi
    if [ "$(stat -c %d -- "$a")" != "$(stat -c %d -- "$(dirname -- "$n")")" ]; then
      die "reprise impossible : $a et $(dirname -- "$n") ne sont pas sur le même disque ; rien n'a changé"
    fi
    if [ -e "$n" ] || [ -L "$n" ]; then
      if [ -L "$n" ] || [ ! -d "$n" ] || [ -n "$(ls -A -- "$n")" ]; then
        die "reprise impossible : $a et $n existent tous les deux ; rien n'a changé (à régler à la main)"
      fi
    fi
  done < <(ancienne_station_paires)
  getent passwd "$A_COMPTE" >/dev/null || die "reprise impossible : compte $A_COMPTE absent ; rien n'a changé"
  if getent passwd "$COMPTE" >/dev/null || getent group "$COMPTE" >/dev/null; then
    die "reprise impossible : le compte $A_COMPTE et le compte ou groupe $COMPTE existent tous les deux ; rien n'a changé"
  fi
  if [ -z "$EDITION" ] && [ -f "$A_UNIT" ]; then
    if grep -q -- "$RTKC_ANCIEN_PREFIXE-station-master" "$A_UNIT"; then EDITION=master; else EDITION=station; fi
    say "nom du programme de l'ancienne Station gardé ($EDITION)"
  fi
  if [ "$LISTEN_DONNE" = 0 ] && [ -f "$A_UNIT.d/listen.conf" ]; then
    a="$(sed -n 's/^Environment=STATION_LISTEN=//p' "$A_UNIT.d/listen.conf" | head -n 1)"
    if [ -n "$a" ]; then LISTEN="$a"; say "adresse de l'interface de l'ancienne Station gardée : $LISTEN"; fi
  fi
  confirm "Reprendre l'ancienne Station (arrêtée, puis configuration, données et compte renommés ; remise en service automatique en cas d'échec) ?" \
    || die "reprise refusée : rien n'a changé"
}

# Après le programme téléchargé et vérifié : l'ancienne Station est arrêtée et reprise.
ancienne_station_reprendre() {
  local a n f u
  ancienne_station_presente || return 0
  [ "${SANS_REPRISE:-0}" = 0 ] || return 0
  SAUV="$VAR-reprise/$(date +%Y%m%d-%H%M%S)"
  install -d -m 0700 -o root -g root "$VAR-reprise" "$SAUV" "$SAUV/systemd" "$SAUV/config"
  REPRISE=1
  trap 'ancienne_station_sortie' EXIT
  say "Reprise de l'ancienne Station (sauvegarde : $SAUV)"
  # Unités de l'ancienne Station et du même rôle : copie exacte (fichiers, alias, dossiers .d),
  # liens d'activation et unités actives relevés.
  for f in "$SYSTEMD_DIR/$RTKC_ANCIEN_PREFIXE-station"* "$SYSTEMD_DIR"/rtkc-station*; do
    if [ ! -e "$f" ] && [ ! -L "$f" ]; then continue; fi
    cp -a -- "$f" "$SAUV/systemd/"
    u=$(basename -- "$f")
    if [ -L "$f" ] || [ -d "$f" ]; then continue; fi
    if systemctl is-active --quiet "$u" 2>/dev/null; then R_ACTIVES+=("$u"); fi
  done
  : > "$SAUV/systemd-liens"
  for f in "$SYSTEMD_DIR"/*.wants/"$RTKC_ANCIEN_PREFIXE-station"* "$SYSTEMD_DIR"/*.wants/rtkc-station*; do
    if [ -L "$f" ]; then printf '%s %s\n' "${f#"$SYSTEMD_DIR"/}" "$(readlink -- "$f")" >> "$SAUV/systemd-liens"; fi
  done
  if [ -L /usr/local/bin/rtkc-station ]; then cp -a -- /usr/local/bin/rtkc-station "$SAUV/lien-rtkc-station"; fi
  for f in "$SYSTEMD_DIR/$RTKC_ANCIEN_PREFIXE-station"* "$SYSTEMD_DIR"/rtkc-station*; do
    case "$f" in *.service|*.path) ;; *) continue ;; esac
    if [ -f "$f" ] && [ ! -L "$f" ]; then systemctl disable --now "$(basename -- "$f")" >/dev/null 2>&1 || true; fi
  done
  if systemctl is-active --quiet "$(basename -- "$A_UNIT")" 2>/dev/null; then
    die "l'ancienne Station ne s'arrête pas"
  fi
  # Alias et liens d'activation restants (l'alias du nouveau nom vers l'ancienne unité ferait
  # écrire la nouvelle unité dans l'ancien fichier).
  for f in "$SYSTEMD_DIR/$RTKC_ANCIEN_PREFIXE-station"* "$SYSTEMD_DIR"/rtkc-station* \
           "$SYSTEMD_DIR"/*.wants/"$RTKC_ANCIEN_PREFIXE-station"* "$SYSTEMD_DIR"/*.wants/rtkc-station*; do
    if [ -L "$f" ]; then rm -f -- "$f"; fi
  done
  systemctl daemon-reload
  while IFS= read -r a; do
    n=${a#*:}; a=${a%%:*}
    [ -d "$a" ] || continue
    if [ -d "$n" ]; then rmdir -- "$n"; fi
    mv -T -- "$a" "$n"
    R_DEPLACES+=("$a:$n")
    echo "  $a → $n"
  done < <(ancienne_station_paires)
  usermod -l "$COMPTE" "$A_COMPTE"
  R_COMPTE=1
  if getent group "$A_COMPTE" >/dev/null; then groupmod -n "$COMPTE" "$A_COMPTE"; R_COMPTE=2; fi
  usermod -d "$VAR" "$COMPTE"
  echo "  compte $A_COMPTE → $COMPTE"
  # Chemins des anciens dossiers dans la configuration (enregistrements, copies…) : réécrits par
  # le compte du service, jamais par root dans un dossier qu'il ne tient pas.
  local expr=()
  for a in "${R_DEPLACES[@]}"; do expr+=(-e "s#${a%%:*}([/\"'[:space:]]|\$)#${a#*:}\\1#g"); done
  if [ -d "$ETC" ] && [ "${#expr[@]}" -gt 0 ]; then
    for f in "$ETC"/*.toml; do
      if [ -L "$f" ] || [ ! -f "$f" ]; then continue; fi
      runuser -u "$COMPTE" -- cat -- "$f" > "$SAUV/config/.lu"
      sed -E "${expr[@]}" "$SAUV/config/.lu" > "$SAUV/config/.nouveau"
      if cmp -s "$SAUV/config/.lu" "$SAUV/config/.nouveau"; then continue; fi
      mv -f -- "$SAUV/config/.lu" "$SAUV/config/$(basename -- "$f")"
      ancienne_station_ecrire "$f" < "$SAUV/config/.nouveau"
      echo "  chemins réécrits : $f (original : $SAUV/config/$(basename -- "$f"))"
    done
    rm -f -- "$SAUV/config/.lu" "$SAUV/config/.nouveau"
  fi
}

# Remplace un fichier de la configuration par l'entrée standard, sous le compte du service, avec
# les mêmes droits.
ancienne_station_ecrire() {
  runuser -u "$COMPTE" -- sh -eu -c '
    t="$1.reprise.$$"
    m=$(stat -c %a -- "$1")
    umask 077
    cat > "$t"
    chmod "$m" -- "$t"
    mv -f -- "$t" "$1"
  ' sh "$1"
}

ancienne_station_sortie() {
  local rc=$?
  # Le retour va à son terme même si l'on refait Ctrl-C, si la session se ferme ou si la sortie du
  # script n'est plus lue (« | tee » arrêté) : interrompu, il laisserait la base sans service.
  trap '' INT TERM HUP PIPE
  set +e
  if [ "${REPRISE_RTKBASE:-0}" = 1 ]; then
    REPRISE_RTKBASE=0
    warn "remplacement de RTKBase non terminé : retour automatique à RTKBase"
    ( rollback )
  fi
  if [ "$REPRISE" = 1 ]; then ancienne_station_remettre; fi
  [ -z "${TMP:-}" ] || rm -rf -- "$TMP"
  exit "$rc"
}

# Échec ou sortie avant que la nouvelle Station réponde : l'ancienne est remise telle qu'elle était.
ancienne_station_remettre() {
  local i a n f l c u
  REPRISE=0
  warn "reprise interrompue : remise en service de l'ancienne Station (sauvegarde gardée : $SAUV)"
  for u in "$(basename -- "$UNIT")" rtkc-station-power.path rtkc-station-os.path rtkc-station-power.service rtkc-station-os.service \
           rtkc-pride-install.path rtkc-pride-install.timer rtkc-pride-install.service; do
    systemctl disable --now "$u" >/dev/null 2>&1
  done
  for f in "$SAUV/config"/*.toml; do
    [ -f "$f" ] || continue
    ancienne_station_ecrire "$ETC/$(basename -- "$f")" < "$f" || warn "configuration non remise : $f"
  done
  if [ "$R_COMPTE" != 0 ]; then
    usermod -d "$A_VAR" "$COMPTE"
    if [ "$R_COMPTE" = 2 ]; then groupmod -n "$A_COMPTE" "$COMPTE" || warn "groupe $COMPTE non renommé"; fi
    usermod -l "$A_COMPTE" "$COMPTE" || warn "compte $COMPTE non renommé en $A_COMPTE"
  fi
  for ((i = ${#R_DEPLACES[@]} - 1; i >= 0; i--)); do
    a=${R_DEPLACES[i]}; n=${a#*:}; a=${a%%:*}
    if [ -d "$n" ] && [ ! -e "$a" ]; then mv -T -- "$n" "$a" || warn "dossier non remis : $n → $a"; fi
  done
  for f in "$SYSTEMD_DIR/$RTKC_ANCIEN_PREFIXE-station"* "$SYSTEMD_DIR"/rtkc-station* \
           "$SYSTEMD_DIR"/*.wants/"$RTKC_ANCIEN_PREFIXE-station"* "$SYSTEMD_DIR"/*.wants/rtkc-station* \
           "$SYSTEMD_DIR"/rtkc-pride-install* "$SYSTEMD_DIR"/*.wants/rtkc-pride-install*; do
    if [ -e "$f" ] || [ -L "$f" ]; then rm -rf -- "$f"; fi
  done
  for f in "$SAUV/systemd"/* "$SAUV/systemd"/.[!.]*; do
    if [ -e "$f" ] || [ -L "$f" ]; then cp -a -- "$f" "$SYSTEMD_DIR/"; fi
  done
  while read -r l c; do
    [ -n "$l" ] || continue
    mkdir -p -- "$SYSTEMD_DIR/$(dirname -- "$l")"
    ln -sfn -- "$c" "$SYSTEMD_DIR/$l"
  done < "$SAUV/systemd-liens"
  if [ -L "$SAUV/lien-rtkc-station" ]; then
    rm -f /usr/local/bin/rtkc-station
    cp -a -- "$SAUV/lien-rtkc-station" /usr/local/bin/rtkc-station
  fi
  systemctl daemon-reload
  for u in "${R_ACTIVES[@]}"; do
    systemctl start "$u" || warn "$u : remise en route impossible"
  done
  if systemctl is-active --quiet "$(basename -- "$A_UNIT")"; then
    warn "ancienne Station remise en service ($(basename -- "$A_UNIT"))"
  else
    warn "ancienne Station PAS en service : sudo systemctl start $(basename -- "$A_UNIT") ; sauvegarde : $SAUV"
  fi
}

# Adresse où joindre la Station depuis cette machine : celle qu'elle écoute, ou l'adresse locale si
# elle écoute partout.
adresse_locale() {
  case "$1" in
    "[::]:"*)      printf '%s\n' "[::1]:${1##*:}" ;;
    0.0.0.0:*|:*)  printf '%s\n' "127.0.0.1:${1##*:}" ;;
    *:*)           printf '%s\n' "$1" ;;
    *)             printf '%s\n' "127.0.0.1:${1:-8080}" ;;
  esac
}

# Adresse de l'interface : [api] listen de station.toml, sinon l'adresse donnée au service.
ancienne_station_adresse() {
  local l=""
  if [ -f "$ETC/station.toml" ]; then
    l="$(runuser -u "$COMPTE" -- awk '/^\[/ { a = ($0 == "[api]") }
      a && /^[[:space:]]*listen[[:space:]]*=/ { sub(/^[^=]*=[[:space:]]*"/, ""); sub(/".*$/, ""); print; exit }' \
      "$ETC/station.toml" 2>/dev/null || true)"
  fi
  adresse_locale "${l:-$LISTEN}"
}

# Nouvelle Station démarrée : elle doit répondre (150 s au plus, attente de l'heure comprise),
# sinon l'ancienne est remise. Puis les anciens fichiers (unités, programmes, scripts) passent
# dans la sauvegarde.
ancienne_station_terminer() {
  local ok=0 adresse f
  [ "$REPRISE" = 1 ] || return 0
  adresse="$(ancienne_station_adresse)"
  say "Contrôle : la Station reprise doit répondre sur $adresse"
  for _ in $(seq 1 75); do
    sleep 2
    systemctl is-active --quiet "$(basename -- "$UNIT")" || continue
    # Sans curl (programme donné par --binary) : service actif depuis 20 s.
    if ! command -v curl >/dev/null; then
      sleep 20
      if systemctl is-active --quiet "$(basename -- "$UNIT")"; then ok=1; fi
      break
    fi
    if curl -gfsS -m 3 "http://$adresse/health" >/dev/null 2>&1; then ok=1; break; fi
  done
  if [ "$ok" != 1 ]; then
    journalctl -u "$(basename -- "$UNIT")" -n 20 --no-pager || true
    die "la Station reprise ne répond pas sur $adresse"
  fi
  REPRISE=0   # ancienne_station_sortie ne fait plus que le ménage (et le retour à RTKBase)
  for f in "$SYSTEMD_DIR/$RTKC_ANCIEN_PREFIXE-station"*; do
    if [ -e "$f" ] || [ -L "$f" ]; then rm -rf -- "$f"; fi
  done
  install -d -m 0700 "$SAUV/bin" "$SAUV/libexec"
  for f in "/usr/local/bin/$RTKC_ANCIEN_PREFIXE-station"*; do
    if [ -e "$f" ] || [ -L "$f" ]; then mv -f -- "$f" "$SAUV/bin/"; fi
  done
  if [ "$A_LIBEXEC" != "$LIBEXEC" ] && [ -d "$A_LIBEXEC" ]; then
    for f in "$A_LIBEXEC"/station-*; do
      if [ -e "$f" ] || [ -L "$f" ]; then mv -f -- "$f" "$SAUV/libexec/"; fi
    done
    rmdir -- "$A_LIBEXEC" 2>/dev/null || true
  fi
  systemctl daemon-reload
  say "Ancienne Station reprise : elle répond sous son nouveau nom ($(basename -- "$UNIT"))"
  echo "  anciens fichiers (unités, programmes, configuration d'origine) : $SAUV"
  echo "  journal d'avant la reprise : journalctl -u $(basename -- "$A_UNIT")"
}
# --- fin de la reprise -------------------------------------------------------------------------

# Liste des antennes de l'IGS : adresse par défaut et contrôle de --antennes-adresse (voir antennes_igs).
ANT_DEFAUT=https://files.igs.org/pub/station/general/igs20.atx
# Contrôle de l'adresse (le programme la revérifie en entier à la lecture) : http:// ou https://,
# 512 caractères au plus, caractères ASCII visibles, sans guillemet, barre inverse ni « # ».
antennes_adresse_valide() {
  local a="$1" LC_ALL=C motif='^[Hh][Tt][Tt][Pp]([Ss])?://[][A-Za-z0-9][!-~]*$'
  [ "${#a}" -le 512 ] || return 1
  [[ "$a" =~ $motif ]] || return 1
  case "$a" in *'"'*|*'\'*|*'#'*) return 1 ;; esac
  return 0
}
[ -z "$ANT_ADRESSE" ] || antennes_adresse_valide "$ANT_ADRESSE" \
  || die "--antennes-adresse : adresse refusée (http:// ou https://, 512 caractères au plus, sans espace)"

# Une seule Station : aucune question. Le nom du programme est celui de --edition (anciens
# scripts), sinon celui déjà installé (réinstallation, mise à jour), sinon rtkc-station.
choose_edition() {
  [ -n "$EDITION" ] && return 0
  if [ -f "$UNIT" ] && grep -q 'rtkc-station-master' "$UNIT"; then
    EDITION=master; say "ancienne Station Master : nom du programme gardé (rtkc-station-master)"
  else
    EDITION=station
  fi
}

# Services RTKBase qui donnent une sortie, activés : liste attendue par --import-rtkbase --enabled.
rtkbase_sorties() {
  local s l=""
  for s in A B C D E F; do
    if systemctl is-enabled --quiet "str2str_ntrip_$s" 2>/dev/null; then l="$l,ntrip_${s,,}"; fi
  done
  if systemctl is-enabled --quiet str2str_rtcm_svr 2>/dev/null; then l="$l,rtcm_svr"; fi
  if systemctl is-enabled --quiet str2str_file 2>/dev/null; then l="$l,file"; fi
  if systemctl is-enabled --quiet str2str_local_ntrip_caster 2>/dev/null; then l="$l,local_caster"; fi
  printf '%s\n' "${l#,}"
}

rtkbase_en_service() {
  systemctl is-enabled --quiet "$1" 2>/dev/null || systemctl is-active --quiet "$1" 2>/dev/null
}

# --listen avec --replace-rtkbase : adresse IP que la Station peut écouter et port de 1 à 65535.
# Une adresse impossible arrêterait RTKBase pour rien.
listen_valide() {
  local LC_ALL=C hote="${1%:*}" n o='(0|[1-9][0-9]{0,2})'
  [[ "$1" =~ ^($o(\.$o){3}|\[[0-9A-Fa-f:.]+\]):[1-9][0-9]{0,4}$ ]] || return 1
  [ "${1##*:}" -le 65535 ] || return 1
  case "$hote" in
    \[*) python3 -I -c 'import ipaddress, sys; ipaddress.IPv6Address(sys.argv[1])' "${hote:1:-1}" 2>/dev/null ;;
    *) for n in ${hote//./ }; do [ "$n" -le 255 ] || return 1; done ;;
  esac
}

# La Station a-t-elle au moins un caster (sortie ntrip ou ntrip_caster) ? $1 : fichier, $2 : compte.
station_a_un_caster() {
  runuser -u "$2" -- awk '/^[[:space:]]*\[/ { s = ($0 ~ /^[[:space:]]*\[\[[[:space:]]*pipeline\.output[[:space:]]*\]\]/) }
    s && /^[[:space:]]*kind[[:space:]]*=[[:space:]]*["\047]ntrip(_caster)?["\047]/ { ok = 1 }
    END { exit !ok }' "$1" 2>/dev/null
}

# Avant tout changement : --replace-rtkbase part d'un RTKBase en service. Une fois RTKBase remplacé,
# ses services sont désactivés : une seconde reprise écrirait une configuration sans caster et un
# relevé vide, donc sans retour possible. Un refus ici ne change rien.
reprise_rtkbase_controler() {
  local releve="$STATE" etc="$ETC" compte="$COMPTE" u en_service="" arretes=""
  listen_valide "$LISTEN" \
    || die "--listen : adresse IP et port attendus (0.0.0.0:8080), reçu « $LISTEN » ; rien n'a changé"
  command -v systemctl >/dev/null || return 0   # refusé plus bas : systemd requis
  if [ "${SANS_REPRISE:-0}" = 0 ] && ancienne_station_presente; then
    releve="$A_STATE_DIR/services.before"; etc="$A_ETC"; compte="$A_COMPTE"
  fi
  for u in $RTKBASE_UNITS; do
    if rtkbase_en_service "$u"; then
      en_service="$en_service $u"
    elif [ -f "$releve" ] && grep -qxF -- "$u" "$releve"; then
      arretes="$arretes $u"
    fi
  done
  if [ -n "$arretes" ] && [ ! -e "$(dirname -- "$releve")/rendu" ]; then
    die "RTKBase est déjà remplacé par la Station (services arrêtés :$arretes) ; rien n'a changé.
    Mettre à jour la Station : sudo bash $0, sans --replace-rtkbase (la configuration est gardée)
    Revenir à RTKBase        : sudo bash $0 --rollback ; une nouvelle reprise est ensuite possible
    Si --rollback ne relance pas un de ces services : le réparer (sudo systemctl unmask <service>
    s'il est masqué), ou, s'il n'existe plus, retirer sa ligne de $releve"
  fi
  [ -n "$en_service" ] || die "aucun service RTKBase actif ni activé : rien à reprendre ; rien n'a changé.
    Mettre à jour la Station : sudo bash $0, sans --replace-rtkbase (la configuration est gardée)
    Reprendre RTKBase        : relancer d'abord ses services (sudo systemctl enable --now <service>)"
  case ",$(rtkbase_sorties)," in
    ,,|,file,)
      if runuser -u "$compte" -- grep -qsE '^[[:space:]]*\[\[[[:space:]]*pipeline\.output' "$etc/station.toml"; then
        die "aucun caster de RTKBase activé ; la reprise effacerait ceux de la Station : rien n'a changé.
    Garder la configuration de la Station : sudo bash $0, sans --replace-rtkbase"
      fi ;;
    *,ntrip_*|*,local_caster,*) ;;
    *)   # serveur RTCM seul, ou avec les fichiers : pas de caster non plus
      if station_a_un_caster "$etc/station.toml" "$compte"; then
        die "aucun caster de RTKBase activé ; la reprise effacerait ceux de la Station : rien n'a changé.
    Garder la configuration de la Station : sudo bash $0, sans --replace-rtkbase"
      fi ;;
  esac
}

[ "$(id -u)" -eq 0 ] || die "à lancer avec sudo"
# Image système en construction : les services sont activés sans parler à systemd, rien ne démarre.
if [ "$IMAGE" = 1 ]; then
  [ "$ACTION" = install ] || die "--image : installation neuve seulement"
  [ -n "$BINARY" ] || die "--image demande --binary (programme d'un paquet déjà vérifié)"
  [ ! -e "$UNIT" ] || die "--image : une Station est déjà installée ici ; rien n'a changé"
  export SYSTEMD_OFFLINE=1
  systemctl() { # sans --now ; « restart » ne fait rien
    local a=() x
    for x in "$@"; do [ "$x" = --now ] || a+=("$x"); done
    [ "${a[0]}" = restart ] || command systemctl "${a[@]}"
  }
fi
if [ "$ACTION" = replace ]; then reprise_rtkbase_controler; fi
# Avant toute installation ou reprise : l’écoute automatique d’une Station
# sans chaîne ne doit pas se disputer le port série avec RTKBase.
# RTKBase entier en service : rendu par --rollback, ou tous ses services relevés rallumés à la main.
# Un seul service rallumé (sa page web) laisse RTKBase remplacé : la Station se met à jour, et
# --replace-rtkbase serait refusé lui aussi.
rtkbase_entier_de_retour() {
  local s
  [ ! -e "$(dirname -- "$1")/rendu" ] || return 0
  [ -s "$1" ] || return 1
  while IFS= read -r s || [ -n "$s" ]; do
    [ -z "$s" ] || rtkbase_en_service "$s" || return 1
  done < "$1"
}
station_neuve_controler() {
  local u etc="$ETC" compte="$COMPTE" releve="$STATE"
  for u in $RTKBASE_UNITS; do
    rtkbase_en_service "$u" || continue
    if [ "$SANS_REPRISE" = 0 ] && ancienne_station_presente; then
      etc="$A_ETC"; compte="$A_COMPTE"; releve="$A_STATE_DIR/services.before"
    fi
    if rtkbase_entier_de_retour "$releve"; then
      die "RTKBase est de nouveau en service ($u). Pour le remplacer : sudo bash $0 --replace-rtkbase"
    fi
    if [ ! -L "$etc" ] && [ -f "$etc/station.toml" ] && runuser -u "$compte" -- sh -eu -c '
      [ ! -L "$1" ] && [ -f "$1" ] &&
        grep -qsE "^[[:space:]]*\[\[[[:space:]]*pipeline[[:space:]]*\]\]" "$1"
    ' sh "$etc/station.toml"; then
      continue
    fi
    die "Le service RTKBase $u est actif ou activé au démarrage. Installation arrêtée avant toute modification.
    Pour remplacer RTKBase : sudo bash $0 --replace-rtkbase"
  done
}
if [ "$ACTION" = install ] && [ "$IMAGE" = 0 ]; then station_neuve_controler; fi
case "$ACTION" in
  install|replace) ancienne_station_controler ;;
  *)
    if ancienne_station_presente; then
      die "Station d'avant le renommage ($A_ETC) : --rollback et --uninstall se font après sa reprise (sudo bash $0), ou avec l'install.sh de son ancienne version"
    fi ;;
esac
case "$ACTION" in
  install|replace) choose_edition ;;
  *) EDITION="${EDITION:-station}" ;;
esac
case "$EDITION" in
  station) BIN=rtkc-station ;;
  master) BIN=rtkc-station-master ;;
  *) die "--edition station ou master" ;;
esac
if ! command -v systemctl >/dev/null || { [ "${IMAGE:-0}" = 0 ] && [ ! -d /run/systemd/system ]; }; then
  die "systemd requis (sinon : image Docker, deploy/station/conteneur/)"
fi

# Root must never operate through service-controlled ancestors. Fixed parent paths
# are root-owned and non-writable by group/others; the service cannot replace entries.
trusted_parent() {
  local p="$1" mode
  while :; do
    [ ! -L "$p" ] && [ -d "$p" ] || die "parent non ordinaire : $p"
    [ "$(stat -c %u -- "$p")" = 0 ] || die "parent non détenu par root : $p"
    mode=$(stat -c %a -- "$p")
    (( (8#$mode & 0022) == 0 )) || die "parent modifiable hors root : $p"
    [ "$p" = / ] && break
    p=$(dirname -- "$p")
  done
}
trusted_parent /etc
trusted_parent /var/lib
for directory in "$ETC" "$VAR" "$STATE_DIR"; do
  [ ! -L "$directory" ] || die "dossier lié refusé : $directory"
  [ ! -e "$directory" ] || [ -d "$directory" ] || die "dossier non ordinaire : $directory"
done
if [ -d "$STATE_DIR" ]; then
  trusted_parent "$STATE_DIR"
fi
if [ -e "$STATE" ] || [ -L "$STATE" ]; then
  [ ! -L "$STATE" ] && [ -f "$STATE" ] && [ "$(stat -c %h -- "$STATE")" = 1 ] \
    && [ "$(stat -c %u -- "$STATE")" = 0 ] || die "relevé de services non sûr"
fi

# Les unités du Hub portent les mêmes noms. Seule la configuration
# attribuée à cette Station permet de toucher au pare-feu commun.
retirer_pare_feu_station() {
  local prefixe=/etc/systemd/system/rtkc-pare-feu outil=/usr/local/sbin/rtkc-pare-feu
  [ -e "$prefixe-config.path" ] || return 0
  if [ -d /opt/rtkc-hub ] || [ -e /etc/systemd/system/rtkc-hub.service ] ||
     ! grep -Fxq -- "PathChanged=$ETC/station.toml" "$prefixe-config.path" ||
     ! grep -Fq -- " --station $ETC/station.toml " "$prefixe-config.service" ||
     ! grep -Fq -- " --station $ETC/station.toml " "$prefixe-surveiller.service"; then
    warn "Pare-feu conservé pour le Hub ou une autre installation. Vérifier ses règles."
    return 0
  fi
  # Empêcher la régénération avant d'arrêter le service qui charge les règles.
  systemctl disable --now rtkc-pare-feu-config.path rtkc-pare-feu-surveiller.timer || return 1
  systemctl stop rtkc-pare-feu-config.service rtkc-pare-feu-surveiller.service || return 1
  systemctl disable --now rtkc-pare-feu.service || return 1
  if command -v nft >/dev/null; then
    # Outil absent : rien à couper si la table n'est pas chargée, vérifié juste après.
    if [ -x "$outil" ]; then "$outil" couper || return 1; fi
    local tables
    tables=$(nft list tables) || return 1
    if grep -Fxq 'table inet rtkc' <<< "$tables"; then return 1; fi
  elif [ -s /etc/rtkc/pare-feu.nft ]; then
    warn "Impossible de vérifier les règles sans nftables."
    return 1
  fi
  if [ "$ACTION" = uninstall ]; then
    rm -f -- "$prefixe.service" "$prefixe-config.path" "$prefixe-config.service" \
      "$prefixe-surveiller.timer" "$prefixe-surveiller.service" "$outil" /etc/rtkc/pare-feu.nft || return 1
  fi
  say "Pare-feu de la Station retiré. Vérifiez la protection des services qui restent."
}

# --- Retour à RTKBase -------------------------------------------------------------------------
rollback() {
  local manquants="" u refus="Retour à RTKBase impossible : relevé absent, vide ou invalide ($STATE). Station inchangée.
    Pour revenir à une autre version de la Station, utilisez son script : sudo bash install.sh --version <ancienne>"
  local -a services=()
  [ -s "$STATE" ] || die "$refus"
  # Valider tout le relevé avant le premier arrêt. Utiliser ensuite cette même liste.
  while IFS= read -r u || [ -n "$u" ]; do
    [ -n "$u" ] || continue
    [[ "$u" != *[[:space:]]* ]] || die "$refus"
    case " $RTKBASE_UNITS " in *" $u "*) services+=("$u") ;; *) die "service inconnu dans le relevé
    $refus" ;; esac
  done < "$STATE"
  [ "${#services[@]}" -gt 0 ] || die "$refus"
  say "Retour à RTKBase"
  systemctl disable --now rtkc-station 2>/dev/null || true
  if systemctl is-active --quiet rtkc-station; then
    die "Station encore active : arrêt nécessaire avant de relancer RTKBase."
  fi
  local protection=0
  retirer_pare_feu_station || protection=1
  for u in "${services[@]}"; do
    if systemctl enable --now "$u" 2>/dev/null; then
      echo "  $u relancé"
    else
      manquants="$manquants $u"; warn "$u : relance impossible"
    fi
  done
  if [ -n "$manquants" ]; then
    warn "retour incomplet, services non relancés :$manquants
    Les réparer (sudo systemctl unmask <service> s'il est masqué), puis : sudo bash $0 --rollback
    S'il n'existe plus : retirer sa ligne de $STATE, puis : sudo bash $0 --rollback"
    return 1
  fi
  : > "$RENDU"
  [ "$protection" = 0 ] || die "RTKBase relancé, mais le retrait du pare-feu reste à vérifier."
}
if [ "$ACTION" = rollback ]; then rollback; exit 0; fi

if [ "$ACTION" = uninstall ]; then
  say "Désinstallation de Station de RTK Community"
  retirer_pare_feu_station || die "Retrait du pare-feu incomplet. Vérifiez les règles avant de relancer la désinstallation."
  systemctl disable --now rtkc-station 2>/dev/null || true
  systemctl disable --now rtkc-station-power.path rtkc-station-power.service 2>/dev/null || true
  systemctl disable --now rtkc-station-os.path rtkc-station-os.service 2>/dev/null || true
  systemctl disable --now rtkc-station-power.path 2>/dev/null || true
  systemctl disable --now rtkc-station-os.path 2>/dev/null || true
  rm -f "$UNIT" /usr/local/bin/rtkc-station /usr/local/bin/rtkc-station-master /usr/local/bin/rtkc-station /usr/local/libexec/rtkc/station-launcher.sh
  rm -f /etc/systemd/system/rtkc-station-power.path /etc/systemd/system/rtkc-station-power.service /usr/local/libexec/rtkc/station-power.sh
  rm -f /etc/systemd/system/rtkc-station-os.path /etc/systemd/system/rtkc-station-os.service /usr/local/libexec/rtkc/station-os.sh
  rm -f /etc/systemd/system/rtkc-station-power.path /etc/systemd/system/rtkc-station-power.service
  rm -f /etc/systemd/system/rtkc-station-os.path /etc/systemd/system/rtkc-station-os.service
  rm -f /usr/local/libexec/rtkc/station-request.py
  systemctl disable --now rtkc-pride-install.path rtkc-pride-install.timer rtkc-pride-install.service 2>/dev/null || true
  if [ -e /opt/pride-pppar/ORIGINE ] && [ -x /usr/local/libexec/rtkc/rtkc-pride ]; then
    bash /usr/local/libexec/rtkc/rtkc-pride retirer --oui || warn "PRIDE PPP-AR non retiré : sudo rtkc-pride retirer"
  fi
  rm -f /etc/systemd/system/rtkc-pride-install.path /etc/systemd/system/rtkc-pride-install.service /etc/systemd/system/rtkc-pride-install.timer
  rm -f /usr/local/libexec/rtkc/station-pride.sh /usr/local/libexec/rtkc/rtkc-pride
  rm -rf /var/lib/rtkc-pride-install
  systemctl daemon-reload
  if [ "$PURGE" = 1 ]; then
    confirm "Effacer aussi $ETC (configuration, mots de passe) et $VAR ?" && rm -rf "$ETC" "$VAR" /var/lib/rtkc-station-os
    echo "  Le compte rtkc est conservé, ainsi que $VAR-reprise et $STATE_DIR s'ils existent."
  else
    echo "  configuration gardée dans $ETC (--purge pour l'effacer)"
  fi
  if [ -s "$STATE" ] && [ ! -e "$RENDU" ]; then
    warn "Pour relancer RTKBase, lancez sudo bash $0 --rollback"
  fi
  exit 0
fi

command -v python3 >/dev/null || die "Python 3 requis pour lire les demandes système de Station"

# Installation neuve : ni programme, ni réglages, ni Station d'avant le renommage. Relevé avant de rien poser.
NEUVE=1
if [ -e /usr/local/bin/rtkc-station ] || [ -e "$ETC/station.toml" ] || [ -d "${A_ETC:-/etc/rtkc-station}" ]; then NEUVE=0; fi

# --- 1. Vérifications -------------------------------------------------------------------------
case "$(uname -m)" in
  aarch64|arm64) TARGET=aarch64-unknown-linux-musl ;;
  armv7l|armv7*|armhf) TARGET=armv7-unknown-linux-musleabihf ;;
  x86_64|amd64) TARGET=x86_64-unknown-linux-musl ;;
  *) die "architecture $(uname -m) non prévue (aarch64, armv7, x86_64) : --from-source" ;;
esac
# --- nom du système : début (deploy/station/test-install-version.py) ---
# os-release est lu dans un sous-shell : il définit VERSION (« 13 (trixie) »), qui remplaçait ici le
# numéro demandé par --version, et toute installation en ligne échouait au téléchargement.
# shellcheck source=/dev/null
SYSTEME="$( (. /etc/os-release && printf '%s' "${PRETTY_NAME:-}") 2>/dev/null || true)"
say "Système : ${SYSTEME:-Linux}, $(uname -m)"
# --- nom du système : fin ---
if command -v timedatectl >/dev/null; then
  [ "$(timedatectl show -p NTPSynchronized --value 2>/dev/null)" = yes ] \
    || warn "heure non synchronisée (NTP) : la latence des flux et les éphémérides en dépendent"
fi

# --- 2. Binaire -------------------------------------------------------------------------------
TMP="$(mktemp -d)"; trap 'rm -rf "$TMP"' EXIT
PAQUET_VERIFIE=""   # dossier du paquet publié décompressé, une fois sa signature vérifiée
BIN_INSTALLE="/usr/local/bin/$BIN"   # programme déjà en place, s'il y en a un
# Version posée par la Station elle-même (bouton de la page, hub) : c'est elle qui tourne. Son programme
# est dans un dossier du service : lancé sous son compte, jamais par root.
VERSION_POSEE="$(runuser -u "$COMPTE" -- "$VAR/bin/current/rtkc-station" --version 2>/dev/null | head -n 1 | awk '{ print $NF }')" || VERSION_POSEE=""
fetch() { curl -fsSL --proto '=https' --tlsv1.2 --retry 3 -o "$2" "$1"; }
if [ -n "$BINARY" ]; then
  [ -x "$BINARY" ] || die "$BINARY introuvable ou non exécutable"
  cp "$BINARY" "$TMP/$BIN"
elif [ "$FROM_SOURCE" = 1 ]; then
  # Station C23 (c_port/station*) : la Station Rust n'est plus construite (sortie du Rust, étape 2).
  say "Construction de la Station C depuis les sources"
  command -v git >/dev/null || die "git requis pour --from-source"
  c23() { for c in gcc-14 clang-18; do command -v "$c" >/dev/null && { echo "$c"; return 0; }; done; return 1; }
  libs_ok() { command -v make >/dev/null && command -v pkg-config >/dev/null \
    && pkg-config --exists libevent_core libevent_extra libevent_openssl openssl zlib jansson; }
  if ! c23 >/dev/null || ! libs_ok; then
    command -v apt-get >/dev/null || die "compilateur C23 (gcc 14 ou clang 18), make, pkg-config, libevent, OpenSSL, zlib et Jansson requis"
    confirm "Installer les outils de construction par apt (gcc-14, make, pkg-config, libevent-dev, libssl-dev, zlib1g-dev, libjansson-dev) ?" \
      || die "outils de construction requis"
    apt-get install -y -q gcc-14 make pkg-config libevent-dev libssl-dev zlib1g-dev libjansson-dev \
      || die "outils de construction introuvables (gcc 14 n'existe qu'à partir de Debian 13 ou Ubuntu 24.04) : installer le paquet publié (sans --from-source) ou --binary"
  fi
  CC_C23="$(c23)" || die "aucun compilateur C23 (gcc 14 ou clang 18) : installer le paquet publié (sans --from-source) ou --binary"
  git clone -q --depth 1 "$SRC_URL" "$TMP/src"
  make -s -C "$TMP/src/c_port" -j"$(nproc)" CC="$CC_C23" BUILD="$TMP/build" "$TMP/build/rtkc-station" \
    || die "construction de la Station C en échec"
  # rtkc-station-master : même programme (une seule Station).
  cp "$TMP/build/rtkc-station" "$TMP/$BIN"
else
  # --- paquet publié : début (deploy/station/test-signature-paquet.py) ---
  # Sans clé de publication dans ce script, aucune version publiée ne peut être vérifiée : arrêt
  # avant tout téléchargement.
  [ -n "$CLE_PUBLICATION" ] || die "ce script ne porte pas encore de clé de publication : aucune version publiée ne peut être vérifiée, donc installée en ligne. Construire depuis les sources (--from-source) ou donner un programme construit sur place (--binary)"
  command -v curl >/dev/null || die "curl requis (ou --binary / --from-source)"
  command -v openssl >/dev/null || die "openssl requis pour vérifier la signature du paquet (sudo apt install openssl ; ou --binary / --from-source)"
  VERSION_CHOISIE=1
  if [ -z "$VERSION" ]; then
    VERSION_CHOISIE=0
    # Dernière version publiée : la redirection de « latest » porte le nom de l'étiquette, « vX.Y.Z »
    # (docs/publication.md). GitHub n'y range jamais une version candidate : une candidate se
    # demande par son numéro (--version X.Y.Z-rc.N).
    tag="$(curl -fsSLI -o /dev/null -w '%{url_effective}' "$REPO_URL/latest" | sed -n 's#.*/tag/v##p')"
    VERSION="${tag:-}"
    [ -n "$VERSION" ] || die "dernière version introuvable sur $REPO_URL : --version, --binary ou --from-source"
  fi
  # « latest » n'est pas signé : celui qui tient la page des versions peut y mettre une ancienne
  # version, correctement signée en son temps. Sans --version, une Station déjà installée ne
  # recule donc jamais ; avec --version, c'est une demande explicite.
  if [ "$VERSION_CHOISIE" = 0 ] && [ -x "$BIN_INSTALLE" ]; then
    installee="${VERSION_POSEE:-}"
    [ -n "$installee" ] || installee="$("$BIN_INSTALLE" --version 2>/dev/null | head -n 1 | awk '{ print $NF }')" || installee=""
    rc=0
    version_anterieure "$VERSION" "$installee" || rc=$?
    case "$rc" in
      0) die "la dernière version publiée ($VERSION) est antérieure à la version installée ($installee) : rien n'est téléchargé ni installé. Si c'est voulu, la demander par son numéro : --version $VERSION" ;;
      1) ;;
      *) warn "version installée (« ${installee:-inconnue} ») ou publiée (« $VERSION ») non comparable : retour à une version antérieure non contrôlé" ;;
    esac
  fi
  base="$REPO_URL/download/v$VERSION"
  # Paquet de la Station C (rtkc-station-c-…) ; les versions publiées avant la sortie du Rust
  # n'ont que le paquet Rust (rtkc-station-…), pris s'il n'y a pas de paquet C.
  nom=""
  for n in "rtkc-station-c-$VERSION-$TARGET" "rtkc-station-$VERSION-$TARGET"; do
    say "Téléchargement de $n.tar.gz"
    if fetch "$base/$n.tar.gz" "$TMP/$n.tar.gz"; then nom="$n"; break; fi
  done
  [ -n "$nom" ] || die "téléchargement impossible : ni $base/rtkc-station-c-$VERSION-$TARGET.tar.gz, ni l'ancien paquet"
  pkg="$nom.tar.gz"
  fetch "$base/SHA256SUMS" "$TMP/SHA256SUMS" || die "SHA256SUMS introuvable"
  fetch "$base/SHA256SUMS.sig" "$TMP/SHA256SUMS.sig" || die "SHA256SUMS.sig introuvable : version non signée, refusée (rien n'est installé)"
  # Signature de SHA256SUMS d'abord, empreinte du paquet ensuite ; rien n'est décompressé avant.
  paquet_publie "$TMP" "$pkg" || die "paquet refusé : rien n'est installé"
  tar -xzf "$TMP/$pkg" -C "$TMP"
  cp "$TMP/$nom/$BIN" "$TMP/$BIN"
  # Le lanceur vient du même paquet vérifié que le programme (étape 5), pas d'un autre endroit.
  PAQUET_VERIFIE="$TMP/$nom"
  # --- paquet publié : fin ---
fi
"$TMP/$BIN" --version >/dev/null || die "le binaire ne démarre pas sur cette machine"
say "$("$TMP/$BIN" --version)"

# --- outil du pare-feu : début (deploy/station/test-pare-feu-empreinte.py) ---
# Outil du pare-feu de la machine, lancé en root à l'étape 5 bis. Il est livré avec la Station et
# n'est jamais téléchargé à part : c'est la copie deploy/pare-feu/rtkc-pare-feu, prise au dépôt du hub.
#   - version publiée installée en ligne : celui du paquet dont la signature vient d'être vérifiée ;
#   - sinon (--binary, --from-source) : à côté du programme donné, à côté de ce script, ou dans l'arbre
#     des sources, avec l'empreinte SHA-256 écrite ici.
# Contrôlé dès maintenant : un outil absent ou différent arrête l'installation avant qu'elle ne touche
# au système (rien n'est exécuté). Nouvelle copie de l'outil : FW_SHA256 ici et sa ligne dans EXPORT
# changent avec elle (docs/publication.md, « Outil du pare-feu »).
FW_SHA256=45aed88b23cdaf543c07fac796a2262ccc9db433b1b565ab340fabfe604b6894
FW_EN_PLACE=/usr/local/sbin/rtkc-pare-feu
pare_feu_empreinte_ok() { [ "$(sha256sum "$1" 2>/dev/null | cut -d' ' -f1)" = "$FW_SHA256" ]; }
FW_TOOL=""
if [ "${NO_FW:-0}" = 0 ] && [ "$ACTION" != rollback ] && [ "$ACTION" != uninstall ]; then
  if [ -n "${PAQUET_VERIFIE:-}" ]; then
    if [ -f "$PAQUET_VERIFIE/rtkc-pare-feu" ]; then FW_TOOL="$PAQUET_VERIFIE/rtkc-pare-feu"; fi
  else
    ici="$(cd "$(dirname "${BASH_SOURCE[0]}")" 2>/dev/null && pwd || echo .)"
    for f in ${BINARY:+"$(dirname -- "$BINARY")/rtkc-pare-feu"} "$ici/rtkc-pare-feu" \
             "$ici/../pare-feu/rtkc-pare-feu" "$TMP/src/deploy/pare-feu/rtkc-pare-feu"; do
      [ -f "$f" ] || continue
      # Copie privée d'abord : ce qui est contrôlé est ce qui sera lancé.
      FW_TOOL="$TMP/rtkc-pare-feu"
      cp -- "$f" "$FW_TOOL" || die "outil du pare-feu illisible ($f) : rien n'est installé"
      if ! pare_feu_empreinte_ok "$FW_TOOL"; then
        rm -f -- "$FW_TOOL"
        die "outil du pare-feu refusé ($f) : empreinte SHA-256 différente de celle attendue ($FW_SHA256) ; rien n'est exécuté ni installé. Prendre install.sh et rtkc-pare-feu dans le même paquet"
      fi
      break
    done
  fi
  if [ -z "$FW_TOOL" ]; then
    # Paquet d'avant cette livraison : un pare-feu déjà posé reste comme il est.
    if [ ! -x "$FW_EN_PLACE" ]; then
      [ -z "${PAQUET_VERIFIE:-}" ] \
        || die "outil du pare-feu introuvable : rien n'est installé et rien n'a changé. La version $VERSION ne contient pas cet outil. Chaque version s'installe avec son propre script (la 1.0.0-rc.1 est remplacée par la 1.0.0-rc.2). Copiez ces deux lignes, avec vos autres options s'il y en a (--sans-pare-feu pour vous passer du pare-feu) :
$(commandes_version "$VERSION")"
      die "outil du pare-feu introuvable : rien n'est installé. Gardez le fichier rtkc-pare-feu du paquet à côté de install.sh. Les paquets 1.0.0-rc.1 et 1.0.0-rc.2 ne l'ont pas : dans le dossier du paquet, lancez « sudo bash install.sh --binary ./rtkc-station » ; ou --sans-pare-feu"
    fi
    warn "ce paquet ne contient pas l'outil du pare-feu : celui de la machine reste comme il est"
  fi
fi
# --- outil du pare-feu : fin ---
# Valider la source une fois, avant toute modification. Le port et l'import
# doivent venir des mêmes octets, même si le fichier original change.
preparer_reglages_rtkbase() {
  local source="$FICHIER_RTKBASE"
  if [ -z "$source" ]; then
    for source in /home/*/rtkbase/settings.conf /opt/rtkbase/settings.conf /usr/local/rtkbase/settings.conf /root/rtkbase/settings.conf; do
      if [ -f "$source" ]; then break; fi
    done
  fi
  SETTINGS="$TMP/settings.conf"
  if ! python3 -I - "$source" "$SETTINGS" <<'PY'
import os
from pathlib import Path
import stat
import sys

# ST_CONFIG_MAX_BYTES, comme le lecteur de la Station.
limite = 4 * 1024 * 1024
def copier(dossier, nom, cible):
    # N'ouvrir que des fichiers ordinaires. Vérifier de nouveau le descripteur obtenu.
    if not stat.S_ISREG(os.stat(nom, dir_fd=dossier, follow_symlinks=False).st_mode):
        sys.exit(1)
    fd = os.open(nom, os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW, dir_fd=dossier)
    info = os.fstat(fd)
    if not stat.S_ISREG(info.st_mode) or not 0 < info.st_size <= limite:
        sys.exit(1)
    with os.fdopen(fd, "rb") as f:
        contenu = f.read(limite + 1)
    if len(contenu) != info.st_size:
        sys.exit(1)
    with cible.open("xb") as copie:
        copie.write(contenu)

try:
    os.umask(0o077)
    chemin, cible = map(Path, sys.argv[1:])
    dossier = os.open(chemin.anchor or ".", os.O_DIRECTORY)
    parents = chemin.parent.parts[1:] if chemin.anchor else chemin.parent.parts
    for partie in parents:
        suivant = os.open(partie, os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=dossier)
        os.close(dossier)
        dossier = suivant
    copier(dossier, chemin.name, cible)
    # L'importeur cherche aussi les profils Septentrio voisins de settings.conf.
    # Garder leurs noms pour la priorité de version. Même plafond de 128 entrées.
    try:
        profils = os.open("receiver_cfg", os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=dossier)
    except FileNotFoundError:
        pass
    else:
        rep = cible.parent / "receiver_cfg"
        with os.scandir(profils) as fichiers:
            for i, entree in enumerate(fichiers):
                if i >= 128:
                    sys.exit("Trop de fichiers dans receiver_cfg (128 au plus).")
                nom = entree.name.lower()
                if nom.startswith("septentrio") and nom.endswith(".cfg"):
                    rep.mkdir(exist_ok=True)
                    copier(profils, entree.name, rep / entree.name)
        os.close(profils)
    os.close(dossier)
except OSError:
    sys.exit(1)
PY
  then
    die "settings.conf ou profil Septentrio illisible. Vérifiez le chemin de --settings et les profils de receiver_cfg (fichiers ordinaires de 4 Mio au plus, sans lien). RTKBase reste en service."
  fi
  say "Reprise de RTKBase : $source"
}
if [ "$ACTION" = replace ]; then preparer_reglages_rtkbase; fi

# Premier changement sur la machine : tout refus ci-dessus la laisse comme elle était.
ancienne_station_reprendre
install -d -m 0700 -o root -g root "$STATE_DIR"

# --- 3. Compte, dossiers, binaire ---------------------------------------------------------------
if ! id rtkc >/dev/null 2>&1; then
  useradd --system --home-dir "$VAR" --no-create-home --shell /usr/sbin/nologin rtkc
fi
getent group dialout >/dev/null && usermod -aG dialout rtkc
install -d -m 0750 -o rtkc -g rtkc "$ETC" "$VAR"
# All operations below the service-owned directory run with service privileges.
runuser -u rtkc -- sh -eu -c '
  [ ! -L "$1/secrets" ] || exit 1
  mkdir -p -- "$1/secrets"
  chmod 0700 -- "$1/secrets"
' sh "$ETC" || die "dossier des secrets refusé"
install -m 0755 "$TMP/$BIN" "/usr/local/bin/$BIN"
# Nouveau nom de commande (renommage rtkc, docs/renommage-rtkc.md) : rtkc-station, lien vers le
# programme installé. Le fichier garde son ancien nom : les mises à jour des anciennes Stations
# (Rust ou C) l'écrivent sous ce nom.
# Sauté quand le programme porte déjà ce nom (copie publiée, où la marque le renomme) : le lien
# remplacerait sinon le programme par un lien vers lui-même (deploy/station/test-install-lien.py).
[ "$BIN" = rtkc-station ] || ln -sfn "$BIN" /usr/local/bin/rtkc-station

# Liste des antennes de l'IGS (Station C, c_port/station-antennes/README.md) : réglage écrit dans
# $ETC/antennes.toml, une seule fois (une réinstallation garde le réglage en place, modifiable
# ensuite dans Réglages › Station). Éteint par défaut : aucun contact extérieur sans « oui ».
antennes_igs() {
  local f="$ETC/antennes.toml" r="" adresse="${ANT_ADRESSE:-$ANT_DEFAUT}" oui=false
  if [ -e "$f" ] || [ -L "$f" ]; then
    say "liste des antennes de l'IGS : réglage déjà en place gardé ($f)"; return 0
  fi
  antennes_adresse_valide "$adresse" || die "--antennes-adresse : adresse refusée (http:// ou https://, 512 caractères au plus)"
  case "$ANT_IGS" in
    oui) oui=true ;;
    non) oui=false ;;
    *)
      if [ "$YES" != 1 ]; then
        echo
        echo "Liste des antennes de l'IGS (International GNSS Service) : la Station peut télécharger"
        echo "le fichier d'antennes de l'IGS pour proposer les noms d'antennes dans ses réglages."
        echo "  adresse : $adresse"
        echo "  Sans téléchargement, le nom de l'antenne se saisit à la main ; on peut l'allumer plus"
        echo "  tard dans Réglages › Station › Liste des antennes de l'IGS."
        printf 'Télécharger la liste des antennes de l'"'"'IGS ? [o/N] '
        if read -r r <"$TTY" 2>/dev/null; then
          case "$r" in o|O|oui|OUI|y|Y|yes) oui=true ;; esac
        else
          echo
        fi
      fi ;;
  esac
  runuser -u rtkc -- sh -eu -c '
    umask 027
    t="$1.tmp.$$"
    printf "%s\n" \
      "# Liste des antennes de l'"'"'IGS (International GNSS Service) pour la page « Position et antenne »" \
      "# de la Station : téléchargement du fichier d'"'"'antennes ANTEX de l'"'"'IGS." \
      "# telechargement = false : aucun contact extérieur (saisie libre du nom d'"'"'antenne)." \
      "# adresse : http:// ou https:// ; défaut $4" \
      "telechargement = $2" \
      "adresse = \"$3\"" > "$t"
    mv -f -- "$t" "$1"
  ' sh "$f" "$oui" "$adresse" "$ANT_DEFAUT" || die "réglage des antennes de l'IGS non écrit ($f)"
  if [ "$oui" = true ]; then
    say "liste des antennes de l'IGS : téléchargement allumé ($adresse)"
  else
    say "liste des antennes de l'IGS : éteinte (saisie libre ; à allumer dans les réglages)"
  fi
}
antennes_igs

# --- 4. Reprise de RTKBase ----------------------------------------------------------------------
# Chemin stable (/dev/serial/by-id/…) d'un port nommé ttyUSB0, ttyACM0…
stable_device() {
  local dev="/dev/${1#/dev/}" l
  for l in /dev/serial/by-id/*; do
    [ -e "$l" ] && [ "$(readlink -f "$l")" = "$(readlink -f "$dev")" ] && { echo "$l"; return 0; }
  done
  echo "$dev"
}

if [ "$ACTION" = replace ]; then
  enabled="$(rtkbase_sorties)"
  if [ -z "$DEVICE" ]; then
    com="$(sed -n "s/^com_port=['\"]\{0,1\}\([^'\"]*\)['\"]\{0,1\}\$/\1/p" "$SETTINGS" | head -1)"
    [ -n "$com" ] && DEVICE="$(stable_device "$com")"
  fi
  args=(--enabled "$enabled")
  [ -n "$DEVICE" ] && args+=(--device "$DEVICE")
  for d in ${DEVICES[@]+"${DEVICES[@]}"}; do args+=(--device "$d"); done
  [ -n "$RTCM_READY" ] && args+=(--rtcm-ready "$RTCM_READY")
  [ -f "$ETC/station.toml" ] && args+=(--replace)
  [ "$FORCE" = 1 ] && args+=(--force)
  # Le parent reste à root. Seul le compte du service peut lire la copie.
  (
    prive=$(mktemp -d -t reprise-rtkbase.XXXXXXXX)
    trap 'rm -rf -- "${prive:?}"' EXIT
    install -o rtkc -g rtkc -m 0600 "$SETTINGS" "$prive/settings.conf"
    if [ -d "$TMP/receiver_cfg" ]; then
      install -d -o root -g rtkc -m 0750 "$prive/receiver_cfg"
      install -o rtkc -g rtkc -m 0600 "$TMP"/receiver_cfg/* "$prive/receiver_cfg/"
    fi
    install -d -o root -g rtkc -m 0750 "$prive"
    SETTINGS="$prive/settings.conf"
    args=(--config "$ETC/station.toml" --import-rtkbase "$SETTINGS" "${args[@]}")
    # Import only with the service identity: no privileged write into service-owned paths.
    runuser -u rtkc -- test -r "$SETTINGS" \
      || die "copie temporaire illisible par rtkc. RTKBase reste en service"
    rc=0; runuser -u rtkc -- "/usr/local/bin/$BIN" "${args[@]}" || rc=$?
    [ "$rc" = 3 ] && die "le récepteur n'envoie pas encore du RTCM 3 : RTKBase reste en service (voir le message ci-dessus)"
    [ "$rc" = 0 ] || die "reprise impossible : RTKBase reste en service"
    echo
  )
  # La configuration reprise n'a pas de table [api] : sans elle, la Station écoute sur 0.0.0.0:8080
  # (STATION_LISTEN ne vaut que pour la création du fichier). --listen y est donc écrit.
  if [ "$LISTEN" != 0.0.0.0:8080 ]; then
    runuser -u rtkc -- sh -eu -c 'printf "\n[api]\nlisten = \"%s\"\n" "$2" >> "$1"' sh "$ETC/station.toml" "$LISTEN" \
      || die "adresse de l'interface non écrite : RTKBase reste en service"
  fi
  runuser -u rtkc -- env STATION_CONFIG="$ETC/station.toml" "/usr/local/bin/$BIN" --check \
    || die "configuration reprise invalide : RTKBase reste en service"
  confirm "Arrêter RTKBase (services désactivés, rien n'est désinstallé) et démarrer Station de RTK Community ?" \
    || { warn "RTKBase reste en service ; configuration de la station prête dans $ETC"; exit 0; }
  # Relevé complet et sur le disque AVANT le premier arrêt : une coupure en route laisse le retour
  # possible. Jamais vide (reprise_rtkbase_controler l'a vu, revérifié ici).
  releve="$(for u in $RTKBASE_UNITS; do if rtkbase_en_service "$u"; then echo "$u"; fi; done)"
  [ -n "$releve" ] || die "aucun service RTKBase en service : relevé précédent gardé, rien n'est arrêté"
  printf '%s\n' "$releve" > "$STATE.nouveau"
  sync -- "$STATE.nouveau"
  mv -f -- "$STATE.nouveau" "$STATE"
  rm -f -- "$RENDU"
  sync -- "$STATE_DIR"
  # Toute sortie du script avant la fin du contrôle (étape 6) revient à RTKBase.
  REPRISE_RTKBASE=1
  trap 'ancienne_station_sortie' EXIT
  for u in $releve; do
    systemctl disable --now "$u" 2>/dev/null || true
  done
  say "Services RTKBase arrêtés : $(tr '\n' ' ' < "$STATE")"
fi

# --- 5. Service --------------------------------------------------------------------------------
# Alias= de l'ancien nom : retiré quand il est le nom même de l'unité. C'est le cas dans le paquet
# renommé (rtkc-station, tools/marque) où ancien et nouveau noms se confondent ; une unité ne peut
# pas être son propre alias (PaquetRenomme de deploy/station/test-install-umask.py).
sans_alias_de_soi() {
  sed -i "/^Alias=$(basename -- "$1")\$/d" "$1"
}
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" 2>/dev/null && pwd || echo .)"
# Lanceur des mises à jour A/B (contrat 17) : à root, hors de portée du service ; la station ne
# touche qu'à $VAR/bin (versions téléchargées, liens current/previous, marqueurs).
LAUNCHER=/usr/local/libexec/rtkc/station-launcher.sh
# Droits explicites, quel que soit l'umask de qui lance ce script (umask 077 de mettre-a-jour.sh,
# ou d'un compte réglé ainsi) : le service, sous le compte rtkc, doit traverser ces dossiers
# pour lancer le lanceur. Avec `mkdir -p`, ils naissaient en 0700 et le service ne démarrait plus
# (« Permission denied », vu par le banc de la voie A). Un dossier déjà fermé est rouvert.
install -d -m 0755 "$(dirname "$(dirname "$LAUNCHER")")" "$(dirname "$LAUNCHER")"
if [ -n "${PAQUET_VERIFIE:-}" ] && [ -f "$PAQUET_VERIFIE/station-launcher.sh" ]; then
  # Version publiée : lanceur du paquet dont la signature vient d'être vérifiée.
  install -m 0755 "$PAQUET_VERIFIE/station-launcher.sh" "$LAUNCHER"
elif [ -f "$HERE/station-launcher.sh" ]; then
  install -m 0755 "$HERE/station-launcher.sh" "$LAUNCHER"
elif [ ! -x "$LAUNCHER" ]; then
  curl -fsSL "https://github.com/rtk-community/rtkc-station/raw/main/deploy/station/station-launcher.sh" -o "$LAUNCHER" \
    && chmod 0755 "$LAUNCHER" || warn "lanceur des mises à jour non installé (hors ligne) : le service lance le binaire directement"
fi
if [ -x "$LAUNCHER" ]; then EXEC="$LAUNCHER /usr/local/bin/$BIN"; else EXEC="/usr/local/bin/$BIN"; fi
# Jamais d'écriture à travers un lien (alias laissé par une ancienne unité).
if [ -L "$UNIT" ]; then rm -f -- "$UNIT"; fi
if [ -f "$HERE/rtkc-station.service" ]; then
  sed -e "s/@BIN@/$BIN/" -e "s#^ExecStart=.*#ExecStart=$EXEC#" "$HERE/rtkc-station.service" > "$UNIT"
  chmod 0644 "$UNIT"
  sans_alias_de_soi "$UNIT"
else
  # Script lancé seul (curl) : le service intégré, identique à deploy/station/rtkc-station.service.
  cat > "$UNIT" <<EOF
[Unit]
Description=Station de RTK Community (base GNSS : récepteur → casters NTRIP, Hub de RTK Community)
After=network-online.target time-sync.target
Wants=network-online.target time-sync.target
[Service]
Type=simple
User=rtkc
Group=rtkc
SupplementaryGroups=dialout systemd-journal
Environment=STATION_CONFIG=$ETC/station.toml
Environment=RUST_LOG=info
Environment=STATION_BASE_DIR=$VAR
OOMPolicy=continue
Environment=STATION_OOM=continue
ExecStart=$EXEC
ExecStartPre=-/usr/local/bin/$BIN --attendre-heure 90
TimeoutStartSec=150
Restart=always
RestartSec=5
WatchdogSec=120
NotifyAccess=main
NoNewPrivileges=yes
ProtectSystem=strict
ProtectHome=yes
PrivateTmp=yes
ReadWritePaths=$ETC $VAR
ProtectKernelTunables=yes
ProtectKernelModules=yes
ProtectControlGroups=yes
RestrictSUIDSGID=yes
LockPersonality=yes
RestrictNamespaces=yes
RestrictAddressFamilies=AF_INET AF_INET6 AF_UNIX AF_NETLINK
SystemCallArchitectures=native
UMask=0077
[Install]
WantedBy=multi-user.target
Alias=rtkc-station.service
EOF
  chmod 0644 "$UNIT"
  sans_alias_de_soi "$UNIT"
fi
# Redémarrage et extinction de la machine depuis la page (Système) : la station, sans privilège
# (NoNewPrivileges), dépose une demande dans $VAR/power ; ce service système l'exécute. Le script
# n'accepte que « reboot » ou « poweroff » et efface la demande avant d'agir.
# Dossier de demandes écrit par la station : jamais un lien symbolique (chown et chmod, root,
# suivraient le lien) ; le script root ne fait qu'y lire une demande, sans suivre de lien.
request_dir() {
  runuser -u rtkc -- sh -eu -c '
    umask 027
    if [ -L "$1" ]; then rm -f -- "$1"; fi
    mkdir -p -- "$1"
    rm -f -- "$1/request"
  ' sh "$1"
}
POWER_DIR="$VAR/power"
install -d -m 0755 /usr/local/libexec /usr/local/libexec/rtkc
cat > /usr/local/libexec/rtkc/station-request.py <<'EOF2'
"""Lecture d'une demande système avec les droits de Station."""
import os
import stat
import sys

base, queue, *allowed = sys.argv[1:]
try:
    flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW
    parent = os.open(base, flags)
    directory = os.open(queue, flags, dir_fd=parent)
    # O_PATH permet de vérifier le type sans ouvrir un tube ou un périphérique.
    path = os.open("request", os.O_PATH | os.O_NOFOLLOW, dir_fd=directory)
    try:
        info = os.fstat(path)
        if not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid():
            sys.exit(1)
        with open(f"/proc/self/fd/{path}", "rb") as request:
            payload = request.read(max(map(len, allowed)) + 1)
    finally:
        current = os.stat("request", dir_fd=directory, follow_symlinks=False)
        if (current.st_dev, current.st_ino) == (info.st_dev, info.st_ino):
            os.unlink("request", dir_fd=directory)
except OSError:
    sys.exit(1)

for action in allowed:
    if payload == action.encode("ascii"):
        print(action)
        sys.exit(0)
sys.exit(1)
EOF2
chmod 0644 /usr/local/libexec/rtkc/station-request.py
request_dir "$POWER_DIR"
cat > /usr/local/libexec/rtkc/station-power.sh <<'EOF2'
#!/bin/sh
# Exécute une demande de la page Système de Station de RTK Community (reboot ou poweroff).
# Le compte rtkc lit et valide les octets avant toute action privilégiée.
set -eu
a="$(runuser -u rtkc -- python3 -I /usr/local/libexec/rtkc/station-request.py "$1" power reboot poweroff)" || exit 0
case "$a" in
  reboot)   logger -t rtkc-station "redémarrage de la machine demandé depuis la page"; exec systemctl reboot ;;
  poweroff) logger -t rtkc-station "extinction de la machine demandée depuis la page"; exec systemctl poweroff ;;
  *)        logger -t rtkc-station "demande inconnue ignorée : $a" ;;
esac
EOF2
chmod 0755 /usr/local/libexec/rtkc/station-power.sh
# Unités sous leur nom rtkc (renommage rtkc, docs/renommage-rtkc.md), avec Alias= de l'ancien nom
# (même rôle, préfixe RTKC_ANCIEN_PREFIXE) : une unité d'avant (fichier ordinaire) est d'abord
# désactivée et retirée, sinon l'alias ne pourrait pas être posé. L'activation pose le lien de
# l'ancien nom, que la Station reconnaît aussi. Copie publiée : l'ancien nom reste l'ancien (préfixe
# protégé) ; la ligne Alias=, que la marque rend égale au nouveau nom, est retirée.
poser_unite() {
  local nouveau=$1 ancien="$RTKC_ANCIEN_PREFIXE-${1#rtkc-}"
  # --sans-reprise (voie A) : l'unité de l'ancienne Station reste telle quelle (désactivée par la
  # voie A, réactivée par son retour-arriere.sh) ; seule la nouvelle est posée.
  if [ "$ancien" != "$nouveau" ] && [ "${SANS_REPRISE:-0}" = 0 ] \
     && [ -f "/etc/systemd/system/$ancien" ] && [ ! -L "/etc/systemd/system/$ancien" ]; then
    systemctl disable --now "$ancien" >/dev/null 2>&1 || true
    rm -f "/etc/systemd/system/$ancien"
  fi
  if [ -L "/etc/systemd/system/$nouveau" ]; then rm -f "/etc/systemd/system/$nouveau"; fi
  awk -v soi="Alias=$nouveau" '$0 != soi' > "/etc/systemd/system/$nouveau"
  chmod 0644 "/etc/systemd/system/$nouveau"
}
poser_unite rtkc-station-power.path <<EOF2
[Unit]
Description=RTKC Station : demandes de redémarrage ou d'extinction de la machine
[Path]
PathExists=$POWER_DIR/request
[Install]
WantedBy=multi-user.target
Alias=rtkc-station-power.path
EOF2
poser_unite rtkc-station-power.service <<EOF2
[Unit]
Description=RTKC Station : redémarrage ou extinction demandé depuis la page
[Service]
Type=oneshot
ExecStart=/usr/local/libexec/rtkc/station-power.sh $VAR
[Install]
Alias=rtkc-station-power.service
EOF2

# Mise à jour du système d'exploitation depuis la page (Système) : même principe ; la station
# dépose « refresh » (apt-get update) ou « upgrade » (update puis upgrade --with-new-pkgs : aucun
# paquet retiré, configurations locales gardées) dans $VAR/os/request. Le service écrit son état,
# l'avancement d'apt (APT::Status-Fd, barre de progression de la page) et le journal d'apt dans
# un dossier à root ($OS_STATUS, lisible par le groupe rtkc), jamais dans le dossier de la
# station : un lien posé par le compte rtkc ne peut pas détourner une écriture de root
# (revue du 7/11, C1).
OS_DIR="$VAR/os"
request_dir "$OS_DIR"
runuser -u rtkc -- rm -f -- "$OS_DIR/state" "$OS_DIR/state.tmp" "$OS_DIR/progress" "$OS_DIR/log"
[ -L "$OS_STATUS" ] && rm -f "$OS_STATUS"
install -d -o root -g rtkc -m 0750 "$OS_STATUS"
cat > /usr/local/libexec/rtkc/station-os.sh <<'EOF2'
#!/bin/bash
# Exécute une demande de la page Système de Station de RTK Community : refresh ou upgrade (apt).
# $1 : dossier de données de Station ; $2 : dossier d'état, à root.
# Le compte rtkc lit et valide les octets avant toute action privilégiée.
set -u
D="$2"
a="$(runuser -u rtkc -- python3 -I /usr/local/libexec/rtkc/station-request.py "$1" os refresh upgrade)" || exit 0
case "$a" in refresh|upgrade) ;; *) logger -t rtkc-station "demande système inconnue ignorée : $a"; exit 0 ;; esac
if [ -L "$D" ] || [ ! -d "$D" ] || [ "$(stat -c %u "$D")" != 0 ]; then
  logger -t rtkc-station "système : dossier d'état $D absent ou pas à root, demande ignorée"; exit 1
fi
umask 022
state() { printf '%s\n' "$*" > "$D/state.tmp" && mv -f "$D/state.tmp" "$D/state"; }
: > "$D/progress"; : > "$D/log"
state "running $a $(date +%s)"
logger -t rtkc-station "système : $a demandé depuis la page"
export DEBIAN_FRONTEND=noninteractive LANG=C LC_ALL=C
APT=(apt-get -q -o APT::Status-Fd=3 -o DPkg::Lock::Timeout=600)
# Place gardée après la mise à jour du système : 300 Mo. Rien n'est commencé s'il en resterait moins.
RESTE_MIN=300000000
octets() { awk -v n="${1//,/}" -v u="$2" 'BEGIN { k = u == "GB" ? 1e9 : u == "MB" ? 1e6 : u == "kB" ? 1e3 : 1; printf "%.0f", n * k }'; }
place() {
  local libre texte a prendre=0 garder=0
  libre="$(df --output=avail -B1 / 2>/dev/null | tail -n 1 | tr -d ' ')"
  [[ "$libre" =~ ^[0-9]+$ ]] || return 0
  if [ "$1" = upgrade ]; then
    # Annonce d'apt, sans rien faire : « Need to get 26.5 MB/40 MB of archives. After this operation, 18.2 MB of additional… »
    texte="$(apt-get -q --assume-no upgrade --with-new-pkgs 2>/dev/null | tr '\n' ' ')"
    a='Need to get ([0-9.,]+) ([kMG]?B)'; [[ "$texte" =~ $a ]] && prendre="$(octets "${BASH_REMATCH[1]}" "${BASH_REMATCH[2]}")"
    a='After this operation, ([0-9.,]+) ([kMG]?B) of additional'; [[ "$texte" =~ $a ]] && garder="$(octets "${BASH_REMATCH[1]}" "${BASH_REMATCH[2]}")"
  fi
  echo "place : $libre octets libres, $((prendre + garder)) nécessaires, $RESTE_MIN gardés" >> "$D/log"
  [ $((libre - prendre - garder)) -ge "$RESTE_MIN" ]
}
manque() { state "failed $a $(date +%s) place"; logger -t rtkc-station "système : place insuffisante, rien n'est mis à jour"; exit 1; }
# Archives des mises à jour passées : elles ne servent plus.
apt-get clean >>"$D/log" 2>&1
place refresh || manque
echo "phase:update" >> "$D/progress"
if ! "${APT[@]}" update 3>>"$D/progress" >>"$D/log" 2>&1; then
  state "failed $a $(date +%s) update"; logger -t rtkc-station "système : apt-get update en échec"; exit 1
fi
if [ "$a" = upgrade ]; then
  place upgrade || manque
  echo "phase:upgrade" >> "$D/progress"
  if ! "${APT[@]}" -y -o Dpkg::Options::=--force-confdef -o Dpkg::Options::=--force-confold \
       upgrade --with-new-pkgs 3>>"$D/progress" >>"$D/log" 2>&1; then
    apt-get clean >>"$D/log" 2>&1
    state "failed $a $(date +%s) upgrade"; logger -t rtkc-station "système : apt-get upgrade en échec"; exit 1
  fi
  apt-get clean >>"$D/log" 2>&1
fi
# Redémarrage nécessaire : drapeau Debian, ou noyau plus récent de la même variante.
rb=0
[ -f /run/reboot-required ] && rb=1
cur="$(uname -r)"; fl="${cur##*-}"
new="$(ls /lib/modules 2>/dev/null | grep -- "-$fl\$" | sort -V | tail -n 1)"
[ -n "$new" ] && [ "$new" != "$cur" ] && [ "$(printf '%s\n%s\n' "$cur" "$new" | sort -V | tail -n 1)" = "$new" ] && rb=1
state "done $a $(date +%s) reboot=$rb"
logger -t rtkc-station "système : $a terminé (redémarrage nécessaire : $rb)"
EOF2
chmod 0755 /usr/local/libexec/rtkc/station-os.sh
poser_unite rtkc-station-os.path <<EOF2
[Unit]
Description=RTKC Station : demandes de mise à jour du système d'exploitation
[Path]
PathExists=$OS_DIR/request
[Install]
WantedBy=multi-user.target
Alias=rtkc-station-os.path
EOF2
poser_unite rtkc-station-os.service <<EOF2
[Unit]
Description=RTKC Station : mise à jour du système demandée depuis la page
After=network-online.target
[Service]
Type=oneshot
TimeoutStartSec=3h
ExecStart=/usr/local/libexec/rtkc/station-os.sh $VAR $OS_STATUS
[Install]
Alias=rtkc-station-os.service
EOF2

# --- PRIDE : début (deploy/station/test-install-pride.py) ---
# PRIDE PPP-AR vérifie la position calculée. Il n'est pas dans nos paquets : « rtkc-pride » le prend chez son
# éditeur. La page dépose une demande (sans aucun paramètre), ce service système l'exécute après la diffusion.
# Installation neuve : la demande est déposée ici ; son échec n'arrête ni ne fait échouer l'installation.
PRIDE_DIR="$VAR/pride-install"
PRIDE_ETAT=/var/lib/rtkc-pride-install
PRIDE_CMD=/usr/local/libexec/rtkc/rtkc-pride
if [ -n "${PAQUET_VERIFIE:-}" ] && [ -f "$PAQUET_VERIFIE/rtkc-pride" ]; then
  install -m 0755 "$PAQUET_VERIFIE/rtkc-pride" "$PRIDE_CMD"
elif [ -f "$HERE/rtkc-pride" ]; then
  install -m 0755 "$HERE/rtkc-pride" "$PRIDE_CMD"
fi
cat > /usr/local/libexec/rtkc/station-pride.sh <<'EOF2'
#!/usr/bin/env bash
# Installe PRIDE à la demande de la page. Arguments : dossier de la demande, dossier d'état, commande, compte.
set -u
demande="$1/demande"; etat="$2"; commande="$3"; compte="$4"
[ -e "$demande" ] || [ -L "$demande" ] || [ -e "$etat/attente" ] || exit 0
install -d -m 0755 "$etat"
dire() { printf '%s\n' "$1" > "$etat/etat.tmp" && chmod 0644 "$etat/etat.tmp" && mv -f "$etat/etat.tmp" "$etat/etat"; }
# L'attente est posée avant de retirer la demande, et ne part qu'à « fait » ou « echec » : après une
# coupure de courant en pleine installation, la minuterie reprend.
: > "$etat/attente"
# Retirée sous le compte qui l'a écrite : un lien posé là ne fait rien effacer d'autre.
runuser -u "$compte" -- rm -f -- "$demande"
# Sans internet (image au premier démarrage, coupure) : la minuterie réessaiera, sans alerte.
if ! curl -fsS --max-time 60 -o /dev/null https://github.com 2>/dev/null; then
  dire attente
  exit 0
fi
dire en_cours
# Les listes d'une image neuve datent de sa construction : les outils à installer s'y trouveraient pas.
command -v gfortran >/dev/null || apt-get update > "$etat/journal.apt" 2>&1 || true
if DEBIAN_FRONTEND=noninteractive bash "$commande" installer --oui > "$etat/journal" 2>&1; then
  dire fait
  rm -f "$etat/attente"
else
  dire echec
  rm -f "$etat/attente"
  logger -t rtkc-station "PRIDE : installation non réussie (voir $etat/journal)" 2>/dev/null || true
  exit 1
fi
EOF2
chmod 0755 /usr/local/libexec/rtkc/station-pride.sh
poser_unite rtkc-pride-install.path <<EOF2
[Unit]
Description=RTKC Station : demandes d'installation de PRIDE PPP-AR
[Path]
PathExists=$PRIDE_DIR/demande
[Install]
WantedBy=multi-user.target
EOF2
poser_unite rtkc-pride-install.service <<EOF2
[Unit]
Description=RTKC Station : installation de PRIDE PPP-AR demandée depuis la page
After=network-online.target rtkc-station.service
Wants=network-online.target
[Service]
Type=oneshot
TimeoutStartSec=12h
# Après la diffusion, pour le processeur comme pour le disque.
Nice=19
CPUSchedulingPolicy=idle
IOSchedulingClass=idle
OOMScoreAdjust=900
ExecStart=/usr/local/libexec/rtkc/station-pride.sh $PRIDE_DIR $PRIDE_ETAT $PRIDE_CMD rtkc
EOF2
poser_unite rtkc-pride-install.timer <<EOF2
[Unit]
Description=RTKC Station : nouvel essai de l'installation de PRIDE restée sans internet
[Timer]
OnBootSec=15min
OnUnitInactiveSec=6h
RandomizedDelaySec=1h
[Install]
WantedBy=timers.target
EOF2
# --- PRIDE : fin ---

# Adresse de l'interface (création au premier démarrage, puis [api] de station.toml).
install -d -m 0755 "$UNIT.d"
printf '[Service]\nEnvironment=STATION_LISTEN=%s\n' "$LISTEN" > "$UNIT.d/listen.conf"
chmod 0644 "$UNIT.d/listen.conf"
systemctl daemon-reload
systemctl enable rtkc-station-power.service rtkc-station-os.service 2>/dev/null || true
systemctl enable --now rtkc-station-power.path 2>/dev/null || warn "redémarrage de la machine depuis la page indisponible (rtkc-station-power.path)"
systemctl enable --now rtkc-station-os.path 2>/dev/null || warn "mise à jour du système depuis la page indisponible (rtkc-station-os.path)"
systemctl enable --now rtkc-pride-install.path 2>/dev/null || warn "installation de PRIDE depuis la page indisponible (rtkc-pride-install.path)"
systemctl enable --now rtkc-pride-install.timer 2>/dev/null || true
# --- version sans prise en charge de zéro chaîne : début ---
# Avant tout lancement, y compris enable --now. Une version ancienne (rc.2) ne
# peut pas lire la configuration initiale : la conserver à côté sous le compte du service.
if [ "${IMAGE:-0}" = 0 ] && [ -f "$ETC/station.toml" ]; then
  runuser -u rtkc -- sh -eu -c '
    cfg="$1"
    [ ! -L "$cfg" ] && [ -f "$cfg" ] || exit 0
    grep -Fq pipeline "$cfg" && exit 0
    [ "$?" = 1 ] || exit 1
    STATION_CONFIG="$cfg" "$2" --check >/dev/null 2>&1 && exit 0
    [ "$?" = 1 ] || exit 1
    copie="$cfg.neuve"
    if [ -e "$copie" ] || [ -L "$copie" ]; then
      nom="$copie-$(date -u +%Y%m%dT%H%M%S)"
      copie="$nom"; i=0
      while [ -e "$copie" ] || [ -L "$copie" ]; do
        i=$((i + 1)); copie="$nom-$i"
      done
    fi
    mv -nT -- "$cfg" "$copie"
    [ ! -e "$cfg" ] && [ ! -L "$cfg" ] || exit 1
    echo "  Version ancienne : configuration sans récepteur conservée dans $copie"
  ' sh "$ETC/station.toml" "/usr/local/bin/$BIN" \
    || die "configuration sans récepteur : contrôle ou mise de côté impossible (vérifier $ETC/station.toml.neuve)"
fi
# --- version sans prise en charge de zéro chaîne : fin ---
# --- version demandée en service : début (deploy/station/test-install-en-service.py) ---
# Une version posée par la Station (bouton de la page, hub) passe avant le programme installé tant que
# celui-ci ne change pas : réinstaller le même programme la laissait en service. L'empreinte relevée par le
# lanceur est donc remplacée : tous les lanceurs oublient alors la version posée et lancent le programme
# installé. Une mise à jour qui attend sa confirmation est rangée dans l'historique.
# Tout se fait sous le compte du service, Station arrêtée ; la version posée reste dans son dossier.
oublier_version_posee() {
  local posees="$VAR/bin"
  runuser -u "$COMPTE" -- sh -c '[ -L "$1/current" ] || [ -e "$1/pending.json" ] || [ -L "$1/pending.json" ]' sh "$posees" || return 0
  trap '' INT TERM HUP   # jusqu'au redémarrage, plus bas : interrompu ici, le script laisserait la base arrêtée
  systemctl stop rtkc-station 2>/dev/null || true
  runuser -u "$COMPTE" -- sh -eu -c '
    b="$1"
    [ ! -L "$b" ] && [ -d "$b" ] || exit 1
    umask 077
    # En cas de coupure, le lanceur doit retrouver soit le contrôle en attente,
    # soit la preuve durable que le programme installé remplace la version posée.
    if [ -L "$b/current" ]; then
      t="$(mktemp "$b/.installed.XXXXXXXX")"
      printf "%064d\n" 0 > "$t"
      mv -fT -- "$t" "$b/installed.sha256"
      sync -- "$b/installed.sha256" "$b"
    fi
    if [ -e "$b/pending.json" ] || [ -L "$b/pending.json" ]; then
      [ ! -L "$b/history" ] || exit 1
      mkdir -p -- "$b/history"
      h="$(mktemp "$b/history/$(date -u +%Y%m%dT%H%M%SZ)-pending-replaced-XXXXXXXX.json")"
      mv -fT -- "$b/pending.json" "$h"
    fi
    sync -- "$b"
  ' sh "$posees" || { systemctl start rtkc-station || true; die "version posée par la Station non écartée ($posees) : la version demandée n'est pas lancée"; }
}
# Le programme installé tourne-t-il vraiment ? Même processus deux fois de suite, une fois le lanceur passé.
# Attente de l'heure comprise. Réponse vide de systemctl : pas de vrai systemd (essais), rien à contrôler.
version_demandee_tourne() {
  local pid avant="" voulue
  voulue="$(sha256sum < "/usr/local/bin/$BIN" | cut -d' ' -f1)"
  for _ in $(seq 1 60); do
    pid="$(systemctl show rtkc-station -p MainPID --value 2>/dev/null || true)"
    [ -n "$pid" ] || return 0
    if [ "$pid" != 0 ] && ! tr '\0' ' ' 2>/dev/null < "/proc/$pid/cmdline" | grep -q -- '--launcher-guard' \
       && [ "$(sha256sum 2>/dev/null < "/proc/$pid/exe" | cut -d' ' -f1)" = "$voulue" ]; then
      [ "$pid" != "$avant" ] || return 0
      avant="$pid"
    else
      avant=""
    fi
    sleep 2
  done
  return 1
}
# --- version demandée en service : fin ---
oublier_version_posee
systemctl enable --now rtkc-station
systemctl restart rtkc-station
trap - INT TERM HUP
ancienne_station_terminer
# --- PRIDE, installation neuve : début (deploy/station/test-install-pride.py) ---
# 64 bits seulement ; « rtkc-pride » contrôle lui-même la mémoire et la place, et dit ce qui manque. Image
# système : rien de PRIDE n'y est mis, la demande y est seulement déposée pour le premier démarrage.
if [ "${NEUVE:-0}" = 1 ] && [ "${SANS_PRIDE:-0}" = 0 ] && [ -x "$PRIDE_CMD" ]; then
  case "$(uname -m)" in
    x86_64|amd64|aarch64|arm64)
      # Image : aucune donnée dans le dossier de la Station ; la minuterie du premier démarrage fera le reste.
      if [ "${IMAGE:-0}" = 1 ] && install -d -m 0755 "$PRIDE_ETAT" && : > "$PRIDE_ETAT/attente"; then
        say "PRIDE PPP-AR n'est pas dans l'image : il sera installé au premier démarrage avec internet"
      elif [ "${IMAGE:-0}" = 0 ] && runuser -u rtkc -- sh -c 'umask 077; mkdir -p "$1" && : > "$1/demande"' sh "$PRIDE_DIR"; then
        say "PRIDE PPP-AR (vérification de la position) : installation lancée à part, la Station n'attend pas"
        echo "  suivi : journalctl -u rtkc-pride-install -f"
      else
        warn "PRIDE non demandé ; plus tard : bouton « Installer PRIDE » de la page"
      fi ;;
    *) say "PRIDE PPP-AR : système 64 bits nécessaire, non installé (la Station calcule sa position sans second avis)" ;;
  esac
fi
# --- PRIDE, installation neuve : fin ---

# --- 5 bis. Pare-feu de la machine (nftables, deploy/pare-feu) ----------------------------------
# Généré depuis station.toml (interface, sorties locales, SNMP) et régénéré quand il change.
if [ "${NO_FW:-0}" = 0 ] && [ "$ACTION" != rollback ] && [ "$ACTION" != uninstall ]; then
  # Outil pris et vérifié à l'étape 2 (paquet signé ou empreinte SHA-256).
  if [ -n "$FW_TOOL" ] && [ -f "$FW_TOOL" ] && command -v python3 >/dev/null 2>&1; then
    if ! command -v nft >/dev/null 2>&1; then
      # Sans nftables, aucune règle ne se pose : l'outil le demande à apt, puis on vérifie.
      say "Pare-feu de la machine : installation de nftables"
      fw_suite="installez nftables, puis relancez cette commande"
      if command -v apt-get >/dev/null 2>&1; then
        if python3 "$FW_TOOL" --station "$ETC/station.toml" installer --sans-appliquer >/dev/null; then
          fw_suite="installez nftables (sudo apt install nftables), puis : sudo rtkc-pare-feu appliquer"
        elif [ "${IMAGE:-0}" = 1 ]; then
          die "--image : outil du pare-feu non installé"
        fi
      fi
    fi
    if ! command -v nft >/dev/null 2>&1; then
      warn "pare-feu non posé, car nftables manque : $fw_suite"
    elif systemctl is-enabled --quiet rtkc-pare-feu.service 2>/dev/null; then
      # Déjà gardé (mise à jour, image système) : outil et règles renouvelés, SSH toujours compris,
      # sans question. Une question laissée sans réponse retirerait le pare-feu en service.
      say "Pare-feu de la machine : déjà en service, gardé"
      { python3 "$FW_TOOL" --station "$ETC/station.toml" installer --sans-appliquer >/dev/null \
        && python3 "$FW_TOOL" --station "$ETC/station.toml" appliquer --automatique; } \
        || warn "pare-feu non renouvelé : les règles d'avant restent ; plus tard : sudo rtkc-pare-feu appliquer"
    elif [ "${YES:-0}" != 1 ] && [ -r /dev/tty ]; then
      say "Pare-feu de la machine (retour automatique en 2 min sans confirmation)"
      python3 "$FW_TOOL" --station "$ETC/station.toml" installer < /dev/tty \
        || warn "pare-feu non posé ; plus tard : sudo rtkc-pare-feu appliquer"
    else
      say "Pare-feu de la machine : outil posé, sans être appliqué"
      python3 "$FW_TOOL" --station "$ETC/station.toml" installer --sans-appliquer \
        || { [ "${IMAGE:-0}" = 0 ] || die "--image : outil du pare-feu non installé"; warn "outil du pare-feu non installé"; }
    fi
  elif [ -n "$FW_TOOL" ]; then
    warn "pare-feu non posé (python3 manque)"
  fi
fi

if [ "${IMAGE:-0}" = 1 ]; then
  say "Image système : Station installée et activée, elle démarrera au premier allumage"
  exit 0
fi

# --- 6. Contrôle après démarrage -----------------------------------------------------------------
port="${LISTEN##*:}"
hote=""
if [ "$ACTION" = replace ]; then
  # Adresse que la Station reprise écoute (écrite dans sa configuration à l'étape 4).
  hote="$(adresse_locale "$LISTEN")"; hote="${hote%:*}"
  say "Contrôle : la station doit recevoir le récepteur dans les 60 s"
  ok=0
  for _ in $(seq 1 30); do
    sleep 2
    if curl -gfsS "http://$hote:$port/api/status" 2>/dev/null | grep -q '"state":"receiving"'; then ok=1; break; fi
  done
  if [ "$ok" = 1 ]; then
    REPRISE_RTKBASE=0
    say "Station de RTK Community reçoit le récepteur ; RTKBase reste installé (retour : sudo bash $0 --rollback)"
  else
    # Le retour se fait à la sortie (ancienne_station_sortie), à l'abri d'une interruption.
    warn "aucune donnée du récepteur en 60 s"
    journalctl -u rtkc-station -n 20 --no-pager || true
    exit 1
  fi
fi
version_demandee_tourne || {
  journalctl -u rtkc-station -n 20 --no-pager || true
  die "la version demandée ($("/usr/local/bin/$BIN" --version | head -n 1)) est installée mais ne tourne pas : voir le journal ci-dessus (journalctl -u rtkc-station)"
}
ip="$(hostname -I 2>/dev/null | awk '{print $1}')"
# Une seule adresse écoutée (--replace-rtkbase --listen) : c'est elle qui est annoncée.
if [ -n "$hote" ] && [ "$hote:$port" = "$LISTEN" ]; then ip="$hote"; fi
say "Station de RTK Community en service : http://${ip:-<adresse>}:$port"
# --- première connexion : début (deploy/station/test-install-code.py) ---
# Seule la rc.2 laisse le fichier absent et écrit le code de son assistant dans le journal.
ligne=""
if [ ! -f "$ETC/station.toml" ]; then
  lancement="$(systemctl show rtkc-station -p InvocationID --value 2>/dev/null || true)"
  for _ in $(seq 1 10); do
    [ ! -f "$ETC/station.toml" ] || break
    ligne="$(journalctl -u rtkc-station ${lancement:+"_SYSTEMD_INVOCATION_ID=$lancement"} -n 50 --no-pager 2>/dev/null \
      | grep 'assistant sur http' | tail -1 || true)"
    [ -n "$ligne" ] && break
    sleep 1
  done
fi
if [ ! -f "$ETC/station.toml" ] || ! runuser -u rtkc -- grep -qsE '^[[:space:]]*\[\[[[:space:]]*pipeline[[:space:]]*\]\]' "$ETC/station.toml"; then
  echo "  premier démarrage : ouvrez cette adresse dans le navigateur de votre ordinateur ou téléphone,"
  echo "  sur le même réseau."
  if [ ! -f "$ETC/station.toml" ]; then
    code="$(grep -oE 'code [A-HJ-NP-Z2-9]{5}-[A-HJ-NP-Z2-9]{5}' <<< "$ligne" | tail -1 | cut -d' ' -f2 || true)"
    if [ -n "$code" ]; then
      echo "  et saisissez le code de l'assistant : $code"
    else
      echo "  Si vous installez la 1.0.0-rc.2, retrouvez son code avec : journalctl -u rtkc-station | grep code"
    fi
  fi
fi
# --- première connexion : fin ---
echo "  journal : journalctl -u rtkc-station -f"

#!/usr/bin/env bash
# Mise à jour d'une Station de RTK Community en service (Station ou ancienne Station Master) vers le
# programme unique de la Station C (une seule Station, AGENTS.md § 1). Paquet de la Station C :
#
#   tar xzf rtkc-station-c-<version>-<cible>.tar.gz
#   cd rtkc-station-c-<version>-<cible> && bash mettre-a-jour.sh
#
# Même voie que deploy/station/mettre-a-jour.sh (contrôle avant tout changement, copie de ce qui
# est en service, retour-arriere.sh à côté), avec le passage au programme unique :
#   1. vérifie la signature de publication, puis l'empreinte de l'archive : SHA256SUMS,
#      SHA256SUMS.sig et l'archive .tar.gz doivent être restés à côté du dossier décompressé ;
#      signature absente ou fausse : arrêt, rien n'est changé (openssl 3 requis). L'archive
#      vérifiée est ensuite décompressée dans un dossier privé : tout ce qui est contrôlé, gardé
#      et installé aux étapes suivantes vient de là, jamais du dossier où ce script se trouve,
#      et un fichier de ce dossier qui diffère de l'archive arrête tout. Ce contrôle rattrape
#      une erreur de fichier ; il ne remplace pas la vérification AVANT de décompresser
#      (docs/publication.md, « Vérifier un paquet téléchargé ») : ce script vient du paquet ;
#   2. reconnaît l'édition en service d'après le service systemd ;
#   3. contrôle la configuration en service avec le NOUVEAU programme, sous le nom qu'il aura
#      pour cette Station (rtkc-station-master pour une ancienne Master : mode pro), avant de
#      toucher à quoi que ce soit : en cas de refus, rien n'est changé ;
#   4. garde une copie du programme en service, de son lanceur, du service systemd, de
#      station.toml, du fichier de provenance et de ce paquet, et écrit retour-arriere.sh ;
#   5. ancienne Master seulement : écrit la provenance « master »
#      (<dossier de la station>/mode-transition/legacy-edition, compte du service, 0600) ;
#   6. installe le programme unique (install.sh --binary ./rtkc-station --edition station :
#      un seul programme, un seul service qui lance rtkc-station) ; pour une ancienne Master,
#      rtkc-station-master devient un lien vers rtkc-station (commandes et scripts
#      existants gardés ; le programme garde le mode pro par la provenance) ;
#   7. vérifie que le service tourne et répond, et donne la commande de retour arrière.
#
# Rien d'autre ne change : station.toml, secrets, enregistrements, dossier de la station (sauf le
# fichier de provenance d'une ancienne Master) restent tels quels, octet pour octet.
#
# Retour arrière : sudo bash <copie>/retour-arriere.sh remet le programme, le lanceur, le service
# et le fichier de provenance d'avant, ensemble.
#
# Options (aucune par défaut) :
#   --vers-programme-unique  exigée pour passer d'un ancien paquet (Station ou Station Master en
#                            Rust) au paquet unique de la Station C. Sans elle, le script fait
#                            seulement les contrôles 1 à 3 (lecture seule), affiche ce qu'il ferait
#                            et s'arrête (code 2) : rien n'est changé. Une Station déjà passée au
#                            programme unique (marque MARQUE ci-dessous) se met à jour sans elle,
#                            comme une Station installée par le install.sh d'un paquet publié
#                            (sans marque : reconnue au numéro du programme, 1.0.0-rc.1 ou après).
#   --sans-pare-feu          transmis à install.sh (voir deploy/station/mettre-a-jour.sh).
#   --sans-reprise           transmis à install.sh. Pour une Station installée à côté d'une
#                            ancienne installation (dossiers ou service à l'ancien nom encore
#                            présents, ancienne Station arrêtée et désactivée) : l'ancienne
#                            installation est laissée telle quelle. Sans l'option, install.sh
#                            voudrait la reprendre : ce script s'arrête alors avant l'étape 1, rien
#                            n'est changé (code 1, même pour le contrôle seul d'un ancien paquet
#                            lancé sans --vers-programme-unique). Jamais ajoutée d'office : c'est
#                            un choix écrit. Elle ne change rien au pare-feu : --sans-pare-feu
#                            reste à donner comme d'habitude.
#                            install.sh refuse, sans rien changer, si l'ancienne Station est encore
#                            active ou activée, ou si un service de cette Station est un lien vers
#                            l'ancienne.
#   --paquet-non-publie      seule dérogation à la signature : paquet construit sur place
#                            (construire.sh), jamais publié. La signature n'est pas vérifiée ;
#                            l'empreinte l'est si SHA256SUMS et l'archive sont à côté du dossier.
#   --version-anterieure     accepte un paquet publié d'une version antérieure à celle en service
#                            (refusé sinon : une ancienne version signée reste signée). Ne lève
#                            pas la version minimale écrite dans ce script (VERSION_MINIMALE).
#
# Essai de bout en bout : c_port/station-paquet/banc/unique.sh (dossiers temporaires, faux
# systemctl, sudo et runuser ; MAJ_RACINE, réservé à cet essai, préfixe les chemins du système).
set -euo pipefail

say() { printf '\n== %s\n' "$*"; }
die() { printf '\nÉCHEC : %s\n' "$*" >&2; exit 1; }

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

INSTALL_OPTS=()
NON_PUBLIE=0
VERSION_ANTERIEURE=0
VERS_UNIQUE=0
SANS_REPRISE=0
for a in "$@"; do
  case "$a" in
    --sans-pare-feu) INSTALL_OPTS+=(--sans-pare-feu) ;;
    --sans-reprise) SANS_REPRISE=1 ;;
    --vers-programme-unique) VERS_UNIQUE=1 ;;
    --paquet-non-publie) NON_PUBLIE=1 ;;
    --version-anterieure) VERSION_ANTERIEURE=1 ;;
    *) die "option inconnue : $a (options : --vers-programme-unique, --sans-pare-feu, --sans-reprise, --paquet-non-publie, --version-anterieure)" ;;
  esac
done
# Toujours après --sans-pare-feu dans la commande passée à install.sh, quel que soit l'ordre donné ici.
if [ "$SANS_REPRISE" = 1 ]; then INSTALL_OPTS+=(--sans-reprise); fi

R="${MAJ_RACINE:-}"
HERE="$(cd "$(dirname "$0")" && pwd)"
STAMP="$(date +%Y%m%d-%H%M)"
SAVE="" # Créé exclusivement après contrôle ; jamais une destination prévisible pour root.
# SRC : dossier d'où viennent le programme et les fichiers installés. Paquet publié : l'archive
# vérifiée, décompressée dans PRIVE (étape 1). Paquet construit sur place : le dossier du script.
SRC="$HERE"
PRIVE=""
CHK=""
cleanup_chk() { [ -z "$CHK" ] || sudo rm -rf -- "$CHK"; [ -z "$PRIVE" ] || rm -rf -- "$PRIVE"; }
trap cleanup_chk EXIT
BINDIR="$R/usr/local/bin"
LAUNCHER="$R/usr/local/libexec/rtkc/station-launcher.sh"
UNIT="$R/etc/systemd/system/rtkc-station.service"
NEW_BIN=rtkc-station
MASTER_BIN=rtkc-station-master
# Marque posée à l'étape 6 : cette Station tourne déjà avec le paquet unique.
MARQUE="$R/usr/local/libexec/rtkc/programme-unique"

command -v systemctl >/dev/null || die "systemd requis"
systemctl cat rtkc-station >/dev/null 2>&1 \
  || die "aucune Station de RTK Community installée ici : nouvelle installation avec sudo bash install.sh"

# Station installée à côté d'une ancienne installation (dossiers ou service à l'ancien nom encore
# présents). Sans --sans-reprise, install.sh voudrait reprendre l'ancienne Station et refuserait,
# à l'étape 6, après la sauvegarde. Arrêt ici, avant tout contrôle et toute écriture. Même test
# que ancienne_station_presente d'install.sh, mêmes trois lignes : service à l'ancien nom en fichier
# ordinaire (pas un lien), ou l'un des deux dossiers (un lien vers un dossier compte). Rien n'est
# décidé d'office : l'option se donne par écrit, et install.sh garde ses propres refus.
# Seule différence : install.sh regarde en root, ce script sous le compte qui le lance. Un ancien
# dossier en lien vers un dossier que ce compte ne peut pas atteindre n'est pas vu ici : le refus
# vient alors d'install.sh, à l'étape 6, comme avant.
RTKC_ANCIEN_PREFIXE=millipede
ETC="$R/etc/rtkc-station"
A_ETC="$R/etc/$RTKC_ANCIEN_PREFIXE-station"
A_VAR="$R/var/lib/$RTKC_ANCIEN_PREFIXE-station"
A_UNIT="$R/etc/systemd/system/$RTKC_ANCIEN_PREFIXE-station.service"
ancienne_station_presente() {
  [ "$A_ETC" != "$ETC" ] || return 1
  if [ -f "$A_UNIT" ] && [ ! -L "$A_UNIT" ]; then return 0; fi
  [ -d "$A_ETC" ] || [ -d "$A_VAR" ]
}
if [ "$SANS_REPRISE" != 1 ] && ancienne_station_presente; then
  A_RESTES=""
  if [ -f "$A_UNIT" ] && [ ! -L "$A_UNIT" ]; then A_RESTES="$A_UNIT"; fi
  for f in "$A_ETC" "$A_VAR"; do
    if [ -d "$f" ]; then A_RESTES="${A_RESTES:+$A_RESTES, }$f"; fi
  done
  die "une ancienne installation est encore présente à côté de cette Station ($A_RESTES) : rien n'a changé. Si l'ancienne Station est arrêtée et désactivée (« systemctl is-active $RTKC_ANCIEN_PREFIXE-station » répond inactive, « systemctl is-enabled $RTKC_ANCIEN_PREFIXE-station » répond disabled) et doit rester telle quelle, relancer la même commande avec --sans-reprise en plus, sans retirer les autres options. Explications dans la documentation du projet : docs/publication.md, « Station installée à côté d'une ancienne installation »"
fi

say "1. Signature et empreinte de l'archive"
if [ "$NON_PUBLIE" = 1 ]; then
  # Dérogation demandée : paquet construit sur place, jamais publié. Comportement d'avant la
  # signature : empreinte contrôlée si SHA256SUMS et l'archive sont là, aucune signature.
  echo "(--paquet-non-publie : la signature de publication n'est PAS vérifiée ; à réserver à un paquet construit sur place)"
  if [ -f "$HERE/../SHA256SUMS" ] && [ -f "$HERE.tar.gz" ]; then
    (cd "$HERE/.." && sha256sum -c --ignore-missing SHA256SUMS) \
      || die "empreinte fausse : archive abîmée, ne pas installer"
  else
    echo "(SHA256SUMS ou archive absents à côté du dossier : empreinte non vérifiée)"
  fi
else
  # Paquet publié : SHA256SUMS, SHA256SUMS.sig et l'archive à côté du dossier décompressé.
  # Les trois fichiers sont d'abord copiés dans un dossier privé (0700, nom imprévisible) : ce
  # qui est vérifié est exactement ce qui est décompressé ensuite, sans qu'un autre compte
  # puisse le changer entre les deux.
  REFUS_PAQUET="paquet refusé, rien n'est changé. Un paquet publié se vérifie avec SHA256SUMS, SHA256SUMS.sig et son archive .tar.gz, gardés à côté de ce dossier. Pour un paquet construit sur place (jamais publié) : --paquet-non-publie"
  NOM_PAQUET="$(basename -- "$HERE")"
  PRIVE="$(mktemp -d)" || die "dossier privé impossible"
  chmod 0700 "$PRIVE"
  for f in SHA256SUMS SHA256SUMS.sig "$NOM_PAQUET.tar.gz"; do
    if [ -f "$HERE/../$f" ]; then
      cp -- "$HERE/../$f" "$PRIVE/$f" || die "copie de $f impossible"
    fi
  done
  paquet_publie "$PRIVE" "$NOM_PAQUET.tar.gz" || die "$REFUS_PAQUET"
  # Tout ce qui suit vient de l'archive vérifiée, pas du dossier où ce script se trouve : ce
  # dossier a pu venir d'ailleurs, rester d'une autre archive du même nom ou être modifié depuis.
  mkdir -- "$PRIVE/paquet" && tar -xzf "$PRIVE/$NOM_PAQUET.tar.gz" -C "$PRIVE/paquet" --no-same-owner \
    || die "archive vérifiée illisible : rien n'est changé"
  SRC="$PRIVE/paquet/$NOM_PAQUET"
  [ -d "$SRC" ] && [ ! -L "$SRC" ] || die "l'archive vérifiée ne contient pas le dossier $NOM_PAQUET : rien n'est changé"
  # Un fichier de ce dossier qui n'est pas celui de l'archive : arrêt, avec son nom.
  while IFS= read -r -d '' f; do
    if [ -L "$HERE/$f" ] || ! cmp -s -- "$SRC/$f" "$HERE/$f"; then
      die "${f#./} : le fichier de ce dossier n'est pas celui de l'archive vérifiée ($NOM_PAQUET.tar.gz). Rien n'est changé. Effacer ce dossier, décompresser de nouveau l'archive, puis relancer"
    fi
  done < <(cd "$SRC" && find . -type f -print0)
  echo "dossier décompressé : identique à l'archive vérifiée ; la suite prend ses fichiers dans l'archive"
fi

say "2. Édition en service"
EXEC="$(systemctl show rtkc-station -p ExecStart --value 2>/dev/null || true)"
case "$EXEC" in
  *"$MASTER_BIN"*) OLD_BIN=$MASTER_BIN; MASTER=1 ;;
  *rtkc-station*) OLD_BIN=$NEW_BIN; MASTER=0 ;;
  *) die "édition introuvable dans le service (ExecStart : ${EXEC:-vide})" ;;
esac
NEW="$SRC/$NEW_BIN"
[ -x "$NEW" ] && [ ! -L "$NEW" ] || die "$NEW_BIN absent du paquet"
# Version posée par la Station elle-même (bouton de la page, hub) : c'est elle qui tourne, et elle que le
# retour arrière doit remettre. Son programme est dans un dossier du service : lancé sous son compte.
POSEE="$(systemctl show rtkc-station -p Environment --value 2>/dev/null | tr ' ' '\n' | sed -n 's/^STATION_BASE_DIR=//p' | head -n1 || true)"
POSEE="${POSEE:-$R/var/lib/rtkc-station}/bin/current/rtkc-station"
TEXTE_POSEE=""
if sudo runuser -u rtkc -- test -x "$POSEE" 2>/dev/null; then
  TEXTE_POSEE="$(sudo runuser -u rtkc -- "$POSEE" --version 2>/dev/null | head -n 1)" || TEXTE_POSEE=""
fi
TEXTE_SERVICE="${TEXTE_POSEE:-$("$BINDIR/$OLD_BIN" --version 2>/dev/null | head -n 1)}" || TEXTE_SERVICE=""
echo "en service : ${TEXTE_SERVICE:-$OLD_BIN, version inconnue}"
echo "nouvelle   : $("$NEW" --version) (programme unique)"
# Paquet publié : pas de retour à une version antérieure sans le demander. Une ancienne version
# reste correctement signée ; la signature ne dit pas qu'elle est encore bonne.
V_SERVICE="$(awk '{ print $NF }' <<< "$TEXTE_SERVICE")"
V_NEUVE="$("$NEW" --version | head -n 1 | awk '{ print $NF }')"
if [ "$NON_PUBLIE" != 1 ]; then
  rc=0
  version_anterieure "$V_NEUVE" "$V_SERVICE" || rc=$?
  case "$rc" in
    0) if [ "$VERSION_ANTERIEURE" = 1 ]; then
         echo "(--version-anterieure : retour demandé de $V_SERVICE à $V_NEUVE)"
       else
         die "ce paquet ($V_NEUVE) est antérieur à la version en service ($V_SERVICE) : rien n'est changé. Si ce retour est voulu : --version-anterieure"
       fi ;;
    1) ;;
    *) echo "(version en service « ${V_SERVICE:-inconnue} » ou nouvelle « $V_NEUVE » non comparable : retour à une version antérieure non contrôlé)" ;;
  esac
fi
if [ "$MASTER" = 1 ]; then
  echo "ancienne Station Master : elle passe au programme unique, avec tous ses réglages et toutes ses fonctions"
fi
if [ -f "$BINDIR/$OLD_BIN" ]; then
  echo "empreinte en service : $(sha256sum "$BINDIR/$OLD_BIN" | cut -d' ' -f1)"
fi
echo "empreinte nouvelle   : $(sha256sum "$NEW" | cut -d' ' -f1)"
if [ -f "$SRC/CONSTRUCTION" ]; then
  echo "paquet : $(head -n1 "$SRC/CONSTRUCTION"), $(sed -n 's/^commit : /commit /p' "$SRC/CONSTRUCTION" | head -n1)"
fi
ENVS="$(systemctl show rtkc-station -p Environment --value 2>/dev/null | tr ' ' '\n' || true)"
CONF="$(printf '%s\n' "$ENVS" | sed -n 's/^STATION_CONFIG=//p' | head -n1)"
CONF="${CONF:-/etc/rtkc-station/station.toml}"
sudo test -f "$CONF" || die "$CONF introuvable"
echo "configuration : $CONF"
# Dossier de la station, comme le programme le calcule (STATION_BASE_DIR, sinon celui de la
# configuration) : la provenance y est lue.
BASE="$(printf '%s\n' "$ENVS" | sed -n 's/^STATION_BASE_DIR=//p' | head -n1)"
BASE="${BASE:-$(dirname -- "$CONF")}"
PROV="$BASE/mode-transition/legacy-edition"
echo "dossier de la station : $BASE"
LISTEN="$(printf '%s\n' "$ENVS" | sed -n 's/^STATION_LISTEN=//p' | head -n1)"
PORT="${LISTEN##*:}"
PORT="${PORT:-8080}"
# Santé de la Station, d'après sa page : bonne ; reserve (elle marche, mais signale un manque : récepteur pas
# vu, sortie pas encore reliée…) ; muette (elle répond, mais signale une panne : récepteur muet, caster qui
# refuse…) ; absente (pas de réponse).
sante() {
  local r
  if r="$(curl -fsS -m 3 "http://127.0.0.1:$PORT/health" 2>/dev/null)"; then
    case "$r" in *'"health":"warn"'*) echo reserve ;; *) echo bonne ;; esac
  elif curl -sS -m 3 "http://127.0.0.1:$PORT/health" >/dev/null 2>&1; then echo muette
  else echo absente; fi
}
# Avec « reserve » : aucun récepteur ou aucune chaîne en marche, donc rien n'est diffusé.
sans_recepteur() { [[ "$1" == "aucun récepteur"* || "$1" == "aucune chaîne active"* ]]; }
raison() { curl -sS -m 3 "http://127.0.0.1:$PORT/health" 2>/dev/null | sed -n 's/.*"reason":"\([^"]*\)".*/\1/p' || true; }
# Avant tout changement : une base qui ne diffusait déjà pas n'empêche pas la mise à jour, et n'est pas prise pour un échec.
for _ in 1 2 3; do
  SANTE_AVANT="$(sante)"
  [ "$SANTE_AVANT" != bonne ] || break
  sleep 2
done
RAISON_AVANT="$(raison)"
DIFFUSAIT=0   # d'après sa page, la base diffusait-elle avant la mise à jour ?
case "$SANTE_AVANT" in
  bonne) DIFFUSAIT=1 ;;
  reserve)
    sans_recepteur "$RAISON_AVANT" || DIFFUSAIT=1
    echo "avant la mise à jour, la Station signale : $RAISON_AVANT" ;;
  muette) echo "avant la mise à jour, la Station répond mais ne diffuse pas : $RAISON_AVANT" ;;
  absente) echo "avant la mise à jour, la page de la Station ne répond pas sur le port $PORT" ;;
esac

say "3. Configuration en service contrôlée par le nouveau programme"
# Sous le nom qu'il aura pour cette Station : rtkc-station-master pour une ancienne Master
# (provenance par le nom : mode pro, comme après l'étape 5), rtkc-station sinon.
CHK_BIN=$NEW_BIN
[ "$MASTER" = 1 ] && CHK_BIN=$MASTER_BIN
CHK=$(sudo mktemp -d "$R/var/tmp/rtkc-maj.XXXXXXXX") || die "dossier de contrôle impossible"
sudo chmod 0755 "$CHK"
sudo install -m 0755 -- "$NEW" "$CHK/$CHK_BIN" || die "copie du programme pour le contrôle impossible"
sudo runuser -u rtkc -- "$CHK/$CHK_BIN" --version >/dev/null 2>&1 \
  || die "le nouveau programme ne se lance pas sous le compte du service (droits, architecture ?) : rien n'a été changé"
sudo runuser -u rtkc -- "$CHK/$CHK_BIN" --config "$CONF" --check \
  || die "le nouveau programme refuse la configuration (messages ci-dessus) : rien n'a été changé"
# Provenance déjà écrite : lisible par le compte du service seulement ; « master », « station »
# ou absente. Toute autre forme est signalée, rien n'est changé.
PROV_AVANT=absente
if sudo runuser -u rtkc -- test -e "$PROV" || sudo runuser -u rtkc -- test -L "$PROV"; then
  sudo runuser -u rtkc -- test -f "$PROV" && ! sudo runuser -u rtkc -- test -L "$PROV" \
    || die "$PROV n'est pas un fichier ordinaire : rien n'a été changé"
  case "$(sudo runuser -u rtkc -- cat -- "$PROV" | od -An -c | tr -d ' \n')" in
    'master\n') PROV_AVANT=master ;;
    'station\n') PROV_AVANT=station ;;
    *) die "$PROV au contenu inattendu : rien n'a été changé" ;;
  esac
fi
echo "provenance en place : $PROV_AVANT"

# install.sh ne pose pas la marque : une Station installée neuve depuis un paquet publié tourne déjà
# avec le programme unique, sans marque. Elle se reconnaît au programme en service : service qui
# lance rtkc-station, « RTKC Station », numéro à partir de la première version publiée. L'ancien
# paquet en Rust annonce 0.1.0.
PREMIERE_UNIQUE=1.0.0-rc.1
deja_unique() {
  local rc=0
  [ "$MASTER" = 0 ] || return 1
  [ "$TEXTE_SERVICE" = "RTKC Station $V_SERVICE" ] || return 1
  version_anterieure "$V_SERVICE" "$PREMIERE_UNIQUE" || rc=$?
  [ "$rc" = 1 ]
}
MARQUE_AVANT=0
if [ -f "$MARQUE" ] && [ ! -L "$MARQUE" ]; then
  MARQUE_AVANT=1
  echo "paquet en service : programme unique ($(head -n1 -- "$MARQUE"))"
elif deja_unique; then
  echo "paquet en service : programme unique (RTKC Station $V_SERVICE)"
elif [ "$VERS_UNIQUE" != 1 ]; then
  say "Ce que ferait la mise à jour (rien n'a été changé)"
  echo "  - copie du programme en service, du lanceur, du service, de station.toml et de ce paquet,"
  echo "    avec un script de retour arrière, dans $HOME/station-avant-maj-$STAMP-…"
  if [ "$MASTER" = 1 ]; then
    echo "  - provenance « master » écrite dans $PROV (ancienne Station Master)"
  fi
  echo "  - installation du programme unique $NEW_BIN (configuration gardée), redémarrage du service"
  if [ "$MASTER" = 1 ]; then
    echo "  - $MASTER_BIN devient un lien vers $NEW_BIN"
  fi
  printf '\nREFUS : passage de l'"'"'ancien paquet au paquet unique sans l'"'"'option --vers-programme-unique.\n' >&2
  printf 'Rien n'"'"'a été changé. Pour le faire : sudo bash mettre-a-jour.sh --vers-programme-unique\n' >&2
  exit 2
fi

umask 077
SAVE=$(mktemp -d "$HOME/station-avant-maj-$STAMP-XXXXXXXX") || die "sauvegarde privée impossible"
say "4. Copie du programme en service et de la configuration : $SAVE"
if [ -n "${TEXTE_POSEE:-}" ]; then
  # shellcheck disable=SC2024
  sudo runuser -u rtkc -- cat -- "$POSEE" > "$SAVE/$OLD_BIN" && chmod 0700 "$SAVE/$OLD_BIN" \
    || die "copie du programme en service impossible ; sauvegarde incomplète dans $SAVE"
elif [ -f "$BINDIR/$OLD_BIN" ]; then
  cp -- "$BINDIR/$OLD_BIN" "$SAVE/$OLD_BIN"
fi
# Programme rtkc-station déjà présent sur une ancienne Master (rare) : gardé aussi.
NEW_AVANT=0
if [ "$MASTER" = 1 ] && [ -e "$BINDIR/$NEW_BIN" ]; then
  NEW_AVANT=1
  cp -- "$BINDIR/$NEW_BIN" "$SAVE/$NEW_BIN.avant"
fi
# Lecture limitée aux droits du service ; écriture sans privilèges dans un dossier neuf.
# shellcheck disable=SC2024
sudo runuser -u rtkc -- cat -- "$CONF" > "$SAVE/station.toml" \
  || die "lecture de la configuration impossible ; sauvegarde incomplète dans $SAVE"
if [ "$PROV_AVANT" != absente ]; then
  # shellcheck disable=SC2024
  sudo runuser -u rtkc -- cat -- "$PROV" > "$SAVE/legacy-edition" \
    || die "lecture de la provenance impossible ; sauvegarde incomplète dans $SAVE"
fi
mkdir -- "$SAVE/kit" && cp -a -- "$SRC/." "$SAVE/kit/" \
  || die "copie du paquet impossible ; sauvegarde incomplète dans $SAVE"
for f in "$LAUNCHER" "$UNIT"; do
  if [ -f "$f" ] && [ ! -L "$f" ]; then
    cp -- "$f" "$SAVE/$(basename -- "$f")" \
      || die "copie de $f impossible ; sauvegarde incomplète dans $SAVE"
  fi
done
# Retour arrière : un script à part, qui ne dépend ni de ce paquet ni de son install.sh.
{
  printf '#!/usr/bin/env bash\n'
  printf '# Retour à la version en service avant la mise à jour du %s (écrit par mettre-a-jour.sh\n' "$STAMP"
  printf '# du paquet de la Station C, programme unique).\n'
  printf 'R=%q\nOLD_BIN=%q\nNEW_BIN=%q\nMASTER=%q\nNEW_AVANT=%q\nCONF=%q\nPROV=%q\nPROV_AVANT=%q\n' \
    "$R" "$OLD_BIN" "$NEW_BIN" "$MASTER" "$NEW_AVANT" "$CONF" "$PROV" "$PROV_AVANT"
  printf 'BINDIR=%q\nLAUNCHER=%q\nUNIT=%q\nMARQUE=%q\nMARQUE_AVANT=%q\n' "$BINDIR" "$LAUNCHER" "$UNIT" "$MARQUE" "$MARQUE_AVANT"
  cat <<'RETOUR'
# Remet le programme, le lanceur, le service et la provenance d'avant, ensemble.
#   sudo bash retour-arriere.sh            la configuration du moment est gardée
#   sudo bash retour-arriere.sh --config   remet aussi le station.toml d'avant la mise à jour
# Rien n'est changé si l'ancien programme refuse la configuration qu'il devrait lire.
set -euo pipefail
die() { printf '\nÉCHEC : %s\n' "$*" >&2; exit 1; }
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WITH_CONFIG=0
case "${1:-}" in
  "") ;;
  --config) WITH_CONFIG=1 ;;
  *) die "usage : sudo bash retour-arriere.sh [--config]" ;;
esac
[ -n "$R" ] || [ "$(id -u)" -eq 0 ] || die "à lancer avec sudo"
[ -f "$HERE/$OLD_BIN" ] || die "$OLD_BIN absent de $HERE : rien n'a été changé"

# 1. Avant tout changement : l'ancien programme, sous le compte du service, lit-il la
#    configuration qu'il aura ?
CHK=$(mktemp -d "$R/var/tmp/rtkc-retour.XXXXXXXX") || die "dossier de contrôle impossible"
trap 'rm -rf -- "$CHK"' EXIT
chmod 0755 "$CHK"
install -m 0755 -- "$HERE/$OLD_BIN" "$CHK/$OLD_BIN"
if [ "$WITH_CONFIG" = 1 ]; then
  [ -f "$HERE/station.toml" ] || die "station.toml absent de $HERE : rien n'a été changé"
  install -m 0600 -- "$HERE/station.toml" "$CHK/station.toml"
  [ -n "$R" ] || chown rtkc "$CHK/station.toml"
  runuser -u rtkc -- "$CHK/$OLD_BIN" --config "$CHK/station.toml" --check >/dev/null \
    || die "l'ancien programme refuse le station.toml gardé : rien n'a été changé"
else
  runuser -u rtkc -- "$CHK/$OLD_BIN" --config "$CONF" --check >/dev/null \
    || die "l'ancien programme refuse la configuration du moment (réglage enregistré depuis la mise à jour ?) : rien n'a été changé ; relancer avec --config pour remettre aussi le station.toml d'avant"
fi

# 2. Fichiers d'avant posés à côté de leur place, puis renommés.
install -m 0755 -- "$HERE/$OLD_BIN" "$BINDIR/$OLD_BIN.retour"
if [ -f "$HERE/station-launcher.sh" ]; then
  install -D -m 0755 -- "$HERE/station-launcher.sh" "$LAUNCHER.retour"
fi
if [ -f "$HERE/rtkc-station.service" ]; then
  install -m 0644 -- "$HERE/rtkc-station.service" "$UNIT.retour"
fi
if [ "$WITH_CONFIG" = 1 ]; then
  runuser -u rtkc -- sh -eu -c '
    umask 077
    cp -p -- "$1" "$1.avant-retour-$2"
    cat > "$1.retour"
    mv -f -- "$1.retour" "$1"
  ' sh "$CONF" "$(date +%Y%m%d-%H%M%S)" < "$HERE/station.toml" \
    || die "remise de station.toml impossible ; programme, lanceur et service pas encore changés"
fi
# Provenance d'avant (compte du service) : remise telle qu'elle était, ou effacée si elle n'existait pas.
if [ "$PROV_AVANT" = absente ]; then
  runuser -u rtkc -- rm -f -- "$PROV"
else
  runuser -u rtkc -- sh -eu -c 'umask 077; cat > "$1.retour"; mv -f -- "$1.retour" "$1"' sh "$PROV" \
    < "$HERE/legacy-edition" || die "remise de la provenance impossible"
fi
# Ancienne Master : le lien rtkc-station-master est remplacé par l'ancien programme
# (mv sur le lien) ; rtkc-station retrouve son état d'avant.
mv -f -- "$BINDIR/$OLD_BIN.retour" "$BINDIR/$OLD_BIN"
if [ "$MASTER" = 1 ]; then
  if [ "$NEW_AVANT" = 1 ]; then
    install -m 0755 -- "$HERE/$NEW_BIN.avant" "$BINDIR/$NEW_BIN"
  else
    rm -f -- "$BINDIR/$NEW_BIN"
  fi
fi
if [ -f "$LAUNCHER.retour" ]; then mv -f -- "$LAUNCHER.retour" "$LAUNCHER"; fi
if [ -f "$UNIT.retour" ]; then mv -f -- "$UNIT.retour" "$UNIT"; fi
# Retour vers un ancien paquet : la marque du programme unique s'en va.
if [ "$MARQUE_AVANT" = 0 ]; then rm -f -- "$MARQUE"; fi
systemctl daemon-reload
systemctl restart rtkc-station

# 3. Contrôle.
LISTEN="$(systemctl show rtkc-station -p Environment --value 2>/dev/null | tr ' ' '\n' | sed -n 's/^STATION_LISTEN=//p' | head -n1 || true)"
PORT="${LISTEN##*:}"
PORT="${PORT:-8080}"
ok=0
for _ in $(seq 1 30); do
  sleep 2
  systemctl is-active --quiet rtkc-station || continue
  if curl -fsS -m 3 "http://127.0.0.1:$PORT/health" >/dev/null 2>&1; then
    ok=1
    break
  fi
done
# La page répond mais signale une panne (récepteur muet…) : le retour est fait, la panne est ailleurs.
if [ "$ok" = 0 ] && systemctl is-active --quiet rtkc-station \
   && curl -sS -m 3 "http://127.0.0.1:$PORT/health" >/dev/null 2>&1; then
  ok=1
  printf '\nLa Station répond mais ne diffuse pas : vérifier le récepteur et les sorties dans sa page.\n'
fi
systemctl --no-pager --lines=8 status rtkc-station || true
[ "$ok" = 1 ] || die "le service ne répond pas sur le port $PORT (journalctl -u rtkc-station -n 40)"
printf '\nRetour fait : %s\n' "$("$BINDIR/$OLD_BIN" --version)"
RETOUR
} > "$SAVE/retour-arriere.sh" || die "script de retour arrière impossible ; sauvegarde incomplète dans $SAVE"
sync -- "$SAVE/station.toml" "$SAVE/retour-arriere.sh" "$SAVE" || die "sauvegarde non synchronisée"
ROLLBACK="sudo bash $SAVE/retour-arriere.sh"

if [ "$MASTER" = 1 ]; then
  say "5. Provenance « master » (le programme unique garde le mode pro)"
  # Écrite par le compte du service, dossier 0700, fichier 0600, jamais à travers un lien.
  if [ "$PROV_AVANT" != master ]; then
    sudo runuser -u rtkc -- sh -eu -c '
      umask 077
      d=$(dirname -- "$1")
      [ ! -L "$d" ] || exit 1
      mkdir -p -- "$d"
      chmod 0700 -- "$d"
      printf "master\n" > "$1.nouveau"
      mv -f -- "$1.nouveau" "$1"
    ' sh "$PROV" || die "provenance non écrite ; rien d'autre n'a été changé (copie : $SAVE)"
  fi
  echo "$PROV : master"
else
  say "5. Provenance : rien à écrire (Station)"
fi

say "6. Installation du programme unique (configuration gardée)"
(cd "$SRC" && sudo bash install.sh --binary "./$NEW_BIN" --edition station ${INSTALL_OPTS[@]+"${INSTALL_OPTS[@]}"}) ||
	die "installation en échec ; retour arrière : $ROLLBACK"
if [ "$MASTER" = 1 ]; then
  # Commandes et scripts qui appellent rtkc-station-master : même programme, même mode.
  sudo ln -sfn -- "$NEW_BIN" "$BINDIR/$MASTER_BIN.lien" && sudo mv -fT -- "$BINDIR/$MASTER_BIN.lien" "$BINDIR/$MASTER_BIN" \
    || die "lien $MASTER_BIN impossible ; retour arrière : $ROLLBACK"
fi

# Marque du paquet unique (version du paquet), pour les mises à jour suivantes.
{ if [ -f "$SRC/CONSTRUCTION" ]; then head -n1 -- "$SRC/CONSTRUCTION"; else "$NEW" --version; fi; } \
  | sudo install -D -m 0644 /dev/stdin "$MARQUE" \
  || die "marque du programme unique non écrite ; retour arrière : $ROLLBACK"

say "7. Contrôle après redémarrage"
SANTE=absente
for _ in $(seq 1 30); do
  sleep 2
  SANTE=absente
  if systemctl is-active --quiet rtkc-station; then SANTE="$(sante)"; fi
  # « reserve » passe souvent tout seul après un redémarrage (sorties qui se relient) : attendu, sauf si la
  # base n'allait déjà pas mieux avant.
  [ "$SANTE" != bonne ] || break
  if [ "$SANTE" = reserve ] && [ "$SANTE_AVANT" != bonne ] && [ "$(raison)" = "$RAISON_AVANT" ]; then break; fi
done
systemctl --no-pager --lines=8 status rtkc-station || true
[ "$SANTE" != absente ] || die "le service ne répond pas sur le port $PORT ; retour arrière : $ROLLBACK"
RAISON="$(raison)"
if [ "$DIFFUSAIT" = 1 ] && { [ "$SANTE" = muette ] || { [ "$SANTE" = reserve ] && sans_recepteur "$RAISON"; }; }; then
  die "la nouvelle version répond, mais la base ne diffuse plus comme avant : $RAISON ; retour arrière : $ROLLBACK"
fi
case "$(systemctl show rtkc-station -p ExecStart --value 2>/dev/null || true)" in
  *"$MASTER_BIN"*) die "le service lance encore $MASTER_BIN ; retour arrière : $ROLLBACK" ;;
esac

say "Mise à jour faite : $("$BINDIR/$NEW_BIN" --version)"
COMME=""; [ "$RAISON" != "$RAISON_AVANT" ] || COMME=", comme avant la mise à jour"
case "$SANTE" in
  muette) printf '\nLa Station répond mais ne diffuse pas%s : %s\n' "$COMME" "$RAISON" ;;
  reserve) printf '\nLa Station signale%s : %s\n' "$COMME" "$RAISON" ;;
esac
cat <<EOF

Page : http://$(hostname -I 2>/dev/null | awk '{print $1}'):$PORT  (Ctrl+Maj+R pour recharger)

Retour arrière, si besoin (programme, lanceur, service et provenance d'avant ; configuration gardée) :
  $ROLLBACK
Si un réglage nouveau a été enregistré depuis (l'ancien programme refuse alors la configuration
et rien n'est changé), remettre aussi le station.toml d'avant :
  $ROLLBACK --config
EOF

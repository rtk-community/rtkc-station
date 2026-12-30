#!/usr/bin/env bash
# Mise à jour d'une Station de RTK Community déjà en service avec ce paquet (binaires à côté de ce script).
# À lancer sur la station, par son propriétaire :
#
#   tar xzf rtkc-station-<version>-<cible>.tar.gz
#   cd rtkc-station-<version>-<cible> && bash mettre-a-jour.sh
#
# Ce que fait le script (rien d'autre) :
#   1. vérifie la signature de publication, puis l'empreinte de l'archive : SHA256SUMS,
#      SHA256SUMS.sig et l'archive .tar.gz doivent être restés à côté du dossier décompressé ;
#      signature absente ou fausse : arrêt, rien n'est changé (openssl 3 requis). L'archive
#      vérifiée est ensuite décompressée dans un dossier privé : tout ce qui est contrôlé, gardé
#      et installé aux étapes suivantes vient de là, jamais du dossier où ce script se trouve,
#      et un fichier de ce dossier qui diffère de l'archive arrête tout. Ce contrôle rattrape
#      une erreur de fichier ; il ne remplace pas la vérification AVANT de décompresser
#      (docs/publication.md, « Vérifier un paquet téléchargé ») : ce script vient du paquet ;
#   2. reconnaît l'édition en service (Station ou Master) d'après le service systemd ;
#   3. contrôle la configuration en service avec la NOUVELLE version, avant de toucher à quoi que
#      ce soit : en cas de refus, rien n'est changé ;
#   4. garde une copie du programme en service, de son lanceur, du service systemd, de
#      station.toml et de ce paquet, et écrit à côté retour-arriere.sh (retour arrière, même
#      après un redémarrage qui viderait /tmp) ;
#   5. installe (install.sh --binary : édition et configuration gardées, service redémarré,
#      coupure de quelques secondes) ;
#   6. vérifie que le service tourne et répond, et donne la commande de retour arrière.
#
# Retour arrière : sudo bash <copie>/retour-arriere.sh remet le programme, le lanceur et le
# service d'avant, ensemble. Le programme et le lanceur vont par paire (le programme passe au
# lanceur des arguments qui changent d'une version à l'autre) : réinstaller l'ancien programme
# avec install.sh de ce paquet lui donnerait le lanceur de ce paquet, avec lequel il peut ne pas
# démarrer (code 78 en boucle ; constat du 11/11 avant la mise à jour du poste d’essai).
#
# Options (aucune par défaut) :
#   --sans-pare-feu   transmis à install.sh : le pare-feu de la machine n'est ni téléchargé, ni
#                     posé, ni régénéré pendant la mise à jour (sans l'option, install.sh le pose
#                     comme à une installation : outil téléchargé, règles appliquées, question
#                     « Tout fonctionne ? » au terminal, retour en 2 min sans réponse).
#   --sans-reprise    transmis à install.sh. Pour une Station installée à côté d'une ancienne
#                     installation (dossiers ou service à l'ancien nom encore présents, ancienne
#                     Station arrêtée et désactivée) : l'ancienne installation est laissée telle
#                     quelle. Sans l'option, install.sh voudrait la reprendre : ce script s'arrête
#                     alors avant l'étape 1, rien n'est changé (code 1). Jamais ajoutée d'office :
#                     c'est un choix écrit. Elle ne change rien au pare-feu : --sans-pare-feu
#                     reste à donner comme d'habitude.
#                     Avec l'option, si l'ancienne Station est encore active ou activée, ou
#                     si un service de cette Station est un lien vers l'ancienne, ce script
#                     s'arrête aussi avant l'étape 1, rien n'est changé (code 1). install.sh
#                     refait ce contrôle en root et garde ses refus.
#   --paquet-non-publie
#                     seule dérogation à la signature : paquet construit sur place, jamais publié.
#                     La signature n'est pas vérifiée ; l'empreinte l'est si SHA256SUMS et
#                     l'archive sont à côté du dossier.
#   --version-anterieure
#                     accepte un paquet publié d'une version antérieure à celle en service (refusé
#                     sinon : une ancienne version signée reste signée). Ne lève pas la version
#                     minimale écrite dans ce script (VERSION_MINIMALE).
#
# Une nouvelle installation, ou la reprise de RTKBase, passe par install.sh (voir son en-tête).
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
SANS_REPRISE=0
for a in "$@"; do
  case "$a" in
    --sans-pare-feu) INSTALL_OPTS+=(--sans-pare-feu) ;;
    --sans-reprise) SANS_REPRISE=1 ;;
    --paquet-non-publie) NON_PUBLIE=1 ;;
    --version-anterieure) VERSION_ANTERIEURE=1 ;;
    *) die "option inconnue : $a (options : --sans-pare-feu, --sans-reprise, --paquet-non-publie, --version-anterieure)" ;;
  esac
done
# Toujours après --sans-pare-feu dans la commande passée à install.sh, quel que soit l'ordre donné ici.
if [ "$SANS_REPRISE" = 1 ]; then INSTALL_OPTS+=(--sans-reprise); fi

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

# R (MAJ_RACINE), réservé aux essais, déplace sous une fausse racine les chemins du système que
# ce script lit ou écrit lui-même : la détection d'une ancienne installation ci-dessous, le
# programme en service, le lanceur, le service et le dossier de contrôle. Vide en service : les
# chemins sont alors ceux d'avant. Le texte de retour-arriere.sh, écrit à l'étape 4, n'en dépend
# pas, sauf par les chemins du lanceur et du service qu'il reçoit ; les essais ne le lancent pas.
R="${MAJ_RACINE:-}"
LAUNCHER="$R/usr/local/libexec/rtkc/station-launcher.sh"
UNIT="$R/etc/systemd/system/rtkc-station.service"
command -v systemctl >/dev/null || die "systemd requis"
# Anciens noms : préfixe protégé de la marque (tools/marque/proteges.tsv).
RTKC_ANCIEN_PREFIXE=millipede
ETC="$R/etc/rtkc-station"
A_ETC="$R/etc/$RTKC_ANCIEN_PREFIXE-station"
A_VAR="$R/var/lib/$RTKC_ANCIEN_PREFIXE-station"
A_UNIT="$R/etc/systemd/system/$RTKC_ANCIEN_PREFIXE-station.service"
N_UNIT="$R/etc/systemd/system/rtkc-station.service"
# Copie publiée (rtkc-station) sur une Station d'avant le renommage (unités, compte et dossiers à
# l'ancien préfixe), qui n'a pas encore de service à son nom (absent, ou simple lien vers
# l'ancien) : la mise à jour ne la reprend pas ; install.sh le fait (configuration, données et
# compte gardés, ancienne Station remise en cas d'échec). Rien n'a changé à ce point.
if [ "$A_UNIT" != "$N_UNIT" ] && [ -f "$A_UNIT" ] && [ ! -L "$A_UNIT" ] \
   && { [ ! -f "$N_UNIT" ] || [ -L "$N_UNIT" ]; }; then
  die "Station d'avant le renommage ($(basename "$A_UNIT")) : elle se reprend avec install.sh, depuis ce dossier : sudo bash install.sh --binary ./rtkc-station"
fi
systemctl cat rtkc-station >/dev/null 2>&1 \
  || die "aucune Station de RTK Community installée ici : nouvelle installation avec sudo bash install.sh"

# Station installée à côté d'une ancienne installation (dossiers ou service à l'ancien nom encore
# présents). Sans --sans-reprise, install.sh voudrait reprendre l'ancienne Station et refuserait,
# à l'étape 5, après la sauvegarde. Arrêt ici, avant tout contrôle et toute écriture. Même test
# que ancienne_station_presente d'install.sh, mêmes trois lignes : service à l'ancien nom en fichier
# ordinaire (pas un lien), ou l'un des deux dossiers (un lien vers un dossier compte). Rien n'est
# décidé d'office : l'option se donne par écrit, et install.sh garde ses propres refus.
# Seule différence : install.sh regarde en root, ce script sous le compte qui le lance. Un ancien
# dossier en lien vers un dossier que ce compte ne peut pas atteindre n'est pas vu ici : le refus
# vient alors d'install.sh, à l'étape 5, comme avant.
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
# Avec --sans-reprise : les deux refus d'install.sh dans ce cas (ancienne_station_controler),
# posés ici aussi, avant l'étape 1. Sans cela le refus arrivait à l'étape 5, après la copie de
# sauvegarde, avec un retour arrière proposé alors que rien n'avait changé. Lecture seule de
# systemd ; install.sh refait le contrôle en root et reste seul juge.
if [ "$SANS_REPRISE" = 1 ] && ancienne_station_presente; then
  if systemctl is-active --quiet "$(basename -- "$A_UNIT")" 2>/dev/null \
     || systemctl is-enabled --quiet "$(basename -- "$A_UNIT")" 2>/dev/null; then
    die "--sans-reprise : l'ancienne Station ($(basename -- "$A_UNIT")) est encore active ou activée : rien n'a changé. L'option demande une ancienne Station arrêtée et désactivée (« systemctl is-active $RTKC_ANCIEN_PREFIXE-station » répond inactive, « systemctl is-enabled $RTKC_ANCIEN_PREFIXE-station » répond disabled)"
  fi
  for f in "$R/etc/systemd/system"/rtkc-station*; do
    if [ -L "$f" ] && case "$(readlink -- "$f")" in *"$RTKC_ANCIEN_PREFIXE-station"*) true ;; *) false ;; esac; then
      die "--sans-reprise : $f est un alias de l'ancienne Station : rien n'a changé (à régler à la main)"
    fi
  done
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
  *rtkc-station-master*) BIN=rtkc-station-master ;;
  *rtkc-station*) BIN=rtkc-station ;;
  *) die "édition introuvable dans le service (ExecStart : ${EXEC:-vide})" ;;
esac
NEW="$SRC/$BIN"
# Programme en service (sous MAJ_RACINE dans les essais : deploy/station/test-signature-paquet.py,
# test-reprise-ancienne.py).
EN_SERVICE="$R/usr/local/bin/$BIN"
[ -x "$NEW" ] || die "$BIN absent du paquet"
# Version posée par la Station elle-même (bouton de la page, hub) : c'est elle qui tourne, et elle que le
# retour arrière doit remettre. Son programme est dans un dossier du service : lancé sous son compte.
POSEE="$(systemctl show rtkc-station -p Environment --value 2>/dev/null | tr ' ' '\n' | sed -n 's/^STATION_BASE_DIR=//p' | head -n1 || true)"
POSEE="${POSEE:-$R/var/lib/rtkc-station}/bin/current/rtkc-station"
TEXTE_POSEE=""
if sudo runuser -u rtkc -- test -x "$POSEE" 2>/dev/null; then
  TEXTE_POSEE="$(sudo runuser -u rtkc -- "$POSEE" --version 2>/dev/null | head -n 1)" || TEXTE_POSEE=""
fi
TEXTE_SERVICE="${TEXTE_POSEE:-$("$EN_SERVICE" --version 2>/dev/null | head -n 1)}" || TEXTE_SERVICE=""
echo "en service : ${TEXTE_SERVICE:-$BIN, version inconnue}"
echo "nouvelle   : $("$NEW" --version)"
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
# Le numéro de version ne distingue pas la Station Rust de la Station C (même « 0.1.0 ») :
# l'empreinte et, pour un paquet de la Station C, la fiche CONSTRUCTION le font.
if [ -f "$EN_SERVICE" ]; then
  echo "empreinte en service : $(sha256sum "$EN_SERVICE" | cut -d' ' -f1)"
fi
echo "empreinte nouvelle   : $(sha256sum "$NEW" | cut -d' ' -f1)"
if [ -f "$SRC/CONSTRUCTION" ]; then
  echo "paquet : $(head -n1 "$SRC/CONSTRUCTION"), $(sed -n 's/^commit : /commit /p' "$SRC/CONSTRUCTION" | head -n1)"
fi
# Configuration du service (STATION_CONFIG de l'unité), sinon l'emplacement habituel. Le dossier
# est fermé au compte courant (secrets) : tout passe par sudo.
CONF="$(systemctl show rtkc-station -p Environment --value 2>/dev/null | tr ' ' '\n' | sed -n 's/^STATION_CONFIG=//p' | head -n1 || true)"
CONF="${CONF:-$R/etc/rtkc-station/station.toml}"
sudo test -f "$CONF" || die "$CONF introuvable"
echo "configuration : $CONF"
LISTEN="$(systemctl show rtkc-station -p Environment --value 2>/dev/null | tr ' ' '\n' | sed -n 's/^STATION_LISTEN=//p' | head -n1 || true)"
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

say "3. Configuration en service contrôlée par la nouvelle version"
# Le contrôle tourne sous le compte du service, qui n'entre pas forcément dans le dossier où le
# paquet a été décompressé (dossier personnel en 0700 sous Debian 13) : copie du programme dans
# un dossier neuf de root, au nom imprévisible, effacé à la sortie (constat du 8/11 sur le poste d’essai).
CHK=$(sudo mktemp -d "$R/var/tmp/rtkc-maj.XXXXXXXX") || die "dossier de contrôle impossible"
sudo chmod 0755 "$CHK"
sudo install -m 0755 -- "$NEW" "$CHK/$BIN" || die "copie du programme pour le contrôle impossible"
sudo runuser -u rtkc -- "$CHK/$BIN" --version >/dev/null 2>&1 \
  || die "la nouvelle version ne se lance pas sous le compte du service (droits, architecture ?) : rien n'a été changé"
sudo runuser -u rtkc -- "$CHK/$BIN" --config "$CONF" --check \
  || die "la nouvelle version refuse la configuration (messages ci-dessus) : rien n'a été changé"

umask 077
SAVE=$(mktemp -d "$HOME/station-avant-maj-$STAMP-XXXXXXXX") || die "sauvegarde privée impossible"
say "4. Copie du programme en service et de la configuration : $SAVE"
if [ -n "${TEXTE_POSEE:-}" ]; then
  # shellcheck disable=SC2024
  sudo runuser -u rtkc -- cat -- "$POSEE" > "$SAVE/$BIN" && chmod 0700 "$SAVE/$BIN" \
    || die "copie du programme en service impossible ; sauvegarde incomplète dans $SAVE"
elif [ -f "$EN_SERVICE" ]; then
  cp -- "$EN_SERVICE" "$SAVE/$BIN"
fi
# Lecture limitée aux droits du service ; écriture sans privilèges dans un dossier neuf.
sudo runuser -u rtkc -- cat -- "$CONF" > "$SAVE/station.toml" \
  || die "lecture de la configuration impossible ; sauvegarde incomplète dans $SAVE"
# Le paquet aussi (pour réinstaller cette version) : décompressé dans /tmp, il disparaîtrait au
# redémarrage suivant.
mkdir -- "$SAVE/kit" && cp -a -- "$SRC/." "$SAVE/kit/" \
  || die "copie du paquet impossible ; sauvegarde incomplète dans $SAVE"
# Lanceur et service en place : ils vont avec le programme gardé, pas avec celui de ce paquet.
for f in "$LAUNCHER" "$UNIT"; do
  if [ -f "$f" ] && [ ! -L "$f" ]; then
    cp -- "$f" "$SAVE/$(basename -- "$f")" \
      || die "copie de $f impossible ; sauvegarde incomplète dans $SAVE"
  fi
done
# Retour arrière : un script à part, qui ne dépend ni de ce paquet ni de son install.sh.
{
  printf '#!/usr/bin/env bash\n'
  printf '# Retour à la version en service avant la mise à jour du %s (écrit par mettre-a-jour.sh).\n' "$STAMP"
  printf 'BIN=%q\nCONF=%q\nLAUNCHER=%q\nUNIT=%q\n' "$BIN" "$CONF" "$LAUNCHER" "$UNIT"
  cat <<'RETOUR'
# Remet le programme, le lanceur et le service d'avant, ensemble (ils vont par paire).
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
[ "$(id -u)" -eq 0 ] || die "à lancer avec sudo"
[ -f "$HERE/$BIN" ] || die "$BIN absent de $HERE : rien n'a été changé"

# 1. Avant tout changement : l'ancien programme, sous le compte du service, lit-il la
#    configuration qu'il aura ? (dossier neuf de root, au nom imprévisible, effacé à la sortie)
CHK=$(mktemp -d /var/tmp/rtkc-retour.XXXXXXXX) || die "dossier de contrôle impossible"
trap 'rm -rf -- "$CHK"' EXIT
chmod 0755 "$CHK"
install -m 0755 -- "$HERE/$BIN" "$CHK/$BIN"
if [ "$WITH_CONFIG" = 1 ]; then
  [ -f "$HERE/station.toml" ] || die "station.toml absent de $HERE : rien n'a été changé"
  install -m 0600 -o rtkc -- "$HERE/station.toml" "$CHK/station.toml"
  runuser -u rtkc -- "$CHK/$BIN" --config "$CHK/station.toml" --check >/dev/null \
    || die "l'ancien programme refuse le station.toml gardé : rien n'a été changé"
else
  runuser -u rtkc -- "$CHK/$BIN" --config "$CONF" --check >/dev/null \
    || die "l'ancien programme refuse la configuration du moment (réglage enregistré depuis la mise à jour ?) : rien n'a été changé ; relancer avec --config pour remettre aussi le station.toml d'avant"
fi

# 2. Fichiers d'avant posés à côté de leur place, puis renommés : le service tourne jusqu'au
#    redémarrage, la coupure est celle d'un redémarrage.
install -m 0755 -- "$HERE/$BIN" "/usr/local/bin/$BIN.retour"
if [ -f "$HERE/station-launcher.sh" ]; then
  install -D -m 0755 -- "$HERE/station-launcher.sh" "$LAUNCHER.retour"
fi
if [ -f "$HERE/rtkc-station.service" ]; then
  install -m 0644 -- "$HERE/rtkc-station.service" "$UNIT.retour"
fi
if [ "$WITH_CONFIG" = 1 ]; then
  # Écrit par le compte du service ; la configuration du moment est gardée à côté.
  runuser -u rtkc -- sh -eu -c '
    umask 077
    cp -p -- "$1" "$1.avant-retour-$2"
    cat > "$1.retour"
    mv -f -- "$1.retour" "$1"
  ' sh "$CONF" "$(date +%Y%m%d-%H%M%S)" < "$HERE/station.toml" \
    || die "remise de station.toml impossible ; programme, lanceur et service pas encore changés"
fi
mv -f -- "/usr/local/bin/$BIN.retour" "/usr/local/bin/$BIN"
if [ -f "$LAUNCHER.retour" ]; then mv -f -- "$LAUNCHER.retour" "$LAUNCHER"; fi
if [ -f "$UNIT.retour" ]; then mv -f -- "$UNIT.retour" "$UNIT"; fi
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
printf '\nRetour fait : %s\n' "$("/usr/local/bin/$BIN" --version)"
RETOUR
} > "$SAVE/retour-arriere.sh" || die "script de retour arrière impossible ; sauvegarde incomplète dans $SAVE"
sync -- "$SAVE/station.toml" "$SAVE/retour-arriere.sh" "$SAVE" || die "sauvegarde non synchronisée"

say "5. Installation (édition et configuration gardées)"
(cd "$SRC" && sudo bash install.sh --binary "./$BIN" ${INSTALL_OPTS[@]+"${INSTALL_OPTS[@]}"}) ||
	die "installation en échec ; retour arrière : sudo bash $SAVE/retour-arriere.sh"

say "6. Contrôle après redémarrage"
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
ROLLBACK="sudo bash $SAVE/retour-arriere.sh"
[ "$SANTE" != absente ] || die "le service ne répond pas sur le port $PORT ; retour arrière : $ROLLBACK"
RAISON="$(raison)"
if [ "$DIFFUSAIT" = 1 ] && { [ "$SANTE" = muette ] || { [ "$SANTE" = reserve ] && sans_recepteur "$RAISON"; }; }; then
  die "la nouvelle version répond, mais la base ne diffuse plus comme avant : $RAISON ; retour arrière : $ROLLBACK"
fi

say "Mise à jour faite : $("$EN_SERVICE" --version)"
COMME=""; [ "$RAISON" != "$RAISON_AVANT" ] || COMME=", comme avant la mise à jour"
case "$SANTE" in
  muette) printf '\nLa Station répond mais ne diffuse pas%s : %s\n' "$COMME" "$RAISON" ;;
  reserve) printf '\nLa Station signale%s : %s\n' "$COMME" "$RAISON" ;;
esac
cat <<EOF

Page : http://$(hostname -I 2>/dev/null | awk '{print $1}'):$PORT  (Ctrl+Maj+R pour recharger)

Retour arrière, si besoin (programme, lanceur et service d'avant ; configuration gardée) :
  $ROLLBACK
Si un réglage nouveau a été enregistré depuis (l'ancien programme refuse alors la configuration
et rien n'est changé), remettre aussi le station.toml d'avant :
  $ROLLBACK --config
EOF

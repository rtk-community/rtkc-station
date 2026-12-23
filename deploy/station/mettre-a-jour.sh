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
#      signature absente ou fausse : arrêt, rien n'est changé (openssl 3 requis). Ce contrôle
#      rattrape une erreur de fichier ; il ne remplace pas la vérification AVANT de décompresser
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
#   --paquet-non-publie
#                     seule dérogation à la signature : paquet construit sur place, jamais publié.
#                     La signature n'est pas vérifiée ; l'empreinte l'est si SHA256SUMS et
#                     l'archive sont à côté du dossier.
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
CLE_PUBLICATION=""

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
# l'empreinte de <dossier>/<archive> écrite dans SHA256SUMS (une ligne et une seule pour ce nom).
# Rien n'est lu dans SHA256SUMS avant que sa signature soit vérifiée.
paquet_publie() {
  local dossier="$1" paquet="$2" attendue obtenue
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
  echo "signature de publication vérifiée (clé $CLE_PUBLICATION), empreinte de $paquet vérifiée"
}
# --- signature de publication : fin ---

INSTALL_OPTS=()
NON_PUBLIE=0
for a in "$@"; do
  case "$a" in
    --sans-pare-feu) INSTALL_OPTS+=(--sans-pare-feu) ;;
    --paquet-non-publie) NON_PUBLIE=1 ;;
    *) die "option inconnue : $a (options : --sans-pare-feu, --paquet-non-publie)" ;;
  esac
done

HERE="$(cd "$(dirname "$0")" && pwd)"
STAMP="$(date +%Y%m%d-%H%M)"
SAVE="" # Créé exclusivement après contrôle ; jamais une destination prévisible pour root.
LAUNCHER=/usr/local/libexec/rtkc/station-launcher.sh
UNIT=/etc/systemd/system/rtkc-station.service

command -v systemctl >/dev/null || die "systemd requis"
# Copie publiée (rtkc-station) sur une Station d'avant le renommage (unités, compte et dossiers à
# l'ancien préfixe, nom protégé de la marque, tools/marque/proteges.tsv) : la mise à jour ne la
# reprend pas ; install.sh le fait (configuration, données et compte gardés, ancienne Station
# remise en cas d'échec). Rien n'a changé à ce point.
RTKC_ANCIEN_PREFIXE=millipede
A_UNIT="/etc/systemd/system/$RTKC_ANCIEN_PREFIXE-station.service"
if [ "$A_UNIT" != "$UNIT" ] && [ -f "$A_UNIT" ] && [ ! -L "$A_UNIT" ]; then
  die "Station d'avant le renommage ($(basename "$A_UNIT")) : elle se reprend avec install.sh, depuis ce dossier : sudo bash install.sh --binary ./rtkc-station"
fi
systemctl cat rtkc-station >/dev/null 2>&1 \
  || die "aucune Station de RTK Community installée ici : nouvelle installation avec sudo bash install.sh"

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
  paquet_publie "$(dirname -- "$HERE")" "$(basename -- "$HERE").tar.gz" \
    || die "paquet refusé, rien n'est changé. Un paquet publié se vérifie avec SHA256SUMS, SHA256SUMS.sig et son archive .tar.gz, gardés à côté de ce dossier. Pour un paquet construit sur place (jamais publié) : --paquet-non-publie"
fi

say "2. Édition en service"
EXEC="$(systemctl show rtkc-station -p ExecStart --value 2>/dev/null || true)"
case "$EXEC" in
  *rtkc-station-master*) BIN=rtkc-station-master ;;
  *rtkc-station*) BIN=rtkc-station ;;
  *) die "édition introuvable dans le service (ExecStart : ${EXEC:-vide})" ;;
esac
NEW="$HERE/$BIN"
[ -x "$NEW" ] || die "$BIN absent du paquet"
echo "en service : $(/usr/local/bin/$BIN --version 2>/dev/null || echo "$BIN, version inconnue")"
echo "nouvelle   : $("$NEW" --version)"
# Le numéro de version ne distingue pas la Station Rust de la Station C (même « 0.1.0 ») :
# l'empreinte et, pour un paquet de la Station C, la fiche CONSTRUCTION le font.
if [ -f "/usr/local/bin/$BIN" ]; then
  echo "empreinte en service : $(sha256sum "/usr/local/bin/$BIN" | cut -d' ' -f1)"
fi
echo "empreinte nouvelle   : $(sha256sum "$NEW" | cut -d' ' -f1)"
if [ -f "$HERE/CONSTRUCTION" ]; then
  echo "paquet : $(head -n1 "$HERE/CONSTRUCTION"), $(sed -n 's/^commit : /commit /p' "$HERE/CONSTRUCTION" | head -n1)"
fi
# Configuration du service (STATION_CONFIG de l'unité), sinon l'emplacement habituel. Le dossier
# est fermé au compte courant (secrets) : tout passe par sudo.
CONF="$(systemctl show rtkc-station -p Environment --value 2>/dev/null | tr ' ' '\n' | sed -n 's/^STATION_CONFIG=//p' | head -n1 || true)"
CONF="${CONF:-/etc/rtkc-station/station.toml}"
sudo test -f "$CONF" || die "$CONF introuvable"
echo "configuration : $CONF"

say "3. Configuration en service contrôlée par la nouvelle version"
# Le contrôle tourne sous le compte du service, qui n'entre pas forcément dans le dossier où le
# paquet a été décompressé (dossier personnel en 0700 sous Debian 13) : copie du programme dans
# un dossier neuf de root, au nom imprévisible, effacé à la sortie (constat du 8/11 sur le poste d’essai).
CHK=""
cleanup_chk() { [ -z "$CHK" ] || sudo rm -rf -- "$CHK"; }
trap cleanup_chk EXIT
CHK=$(sudo mktemp -d /var/tmp/rtkc-maj.XXXXXXXX) || die "dossier de contrôle impossible"
sudo chmod 0755 "$CHK"
sudo install -m 0755 -- "$NEW" "$CHK/$BIN" || die "copie du programme pour le contrôle impossible"
sudo runuser -u rtkc -- "$CHK/$BIN" --version >/dev/null 2>&1 \
  || die "la nouvelle version ne se lance pas sous le compte du service (droits, architecture ?) : rien n'a été changé"
sudo runuser -u rtkc -- "$CHK/$BIN" --config "$CONF" --check \
  || die "la nouvelle version refuse la configuration (messages ci-dessus) : rien n'a été changé"

umask 077
SAVE=$(mktemp -d "$HOME/station-avant-maj-$STAMP-XXXXXXXX") || die "sauvegarde privée impossible"
say "4. Copie du programme en service et de la configuration : $SAVE"
if [ -f "/usr/local/bin/$BIN" ]; then
  cp -- "/usr/local/bin/$BIN" "$SAVE/$BIN"
fi
# Lecture limitée aux droits du service ; écriture sans privilèges dans un dossier neuf.
sudo runuser -u rtkc -- cat -- "$CONF" > "$SAVE/station.toml" \
  || die "lecture de la configuration impossible ; sauvegarde incomplète dans $SAVE"
# Le paquet aussi (pour réinstaller cette version) : décompressé dans /tmp, il disparaîtrait au
# redémarrage suivant.
mkdir -- "$SAVE/kit" && cp -a -- "$HERE/." "$SAVE/kit/" \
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
  if systemctl is-active --quiet rtkc-station && curl -fsS -m 3 "http://127.0.0.1:$PORT/health" >/dev/null 2>&1; then
    ok=1
    break
  fi
done
systemctl --no-pager --lines=8 status rtkc-station || true
[ "$ok" = 1 ] || die "le service ne répond pas sur le port $PORT (journalctl -u rtkc-station -n 40)"
printf '\nRetour fait : %s\n' "$("/usr/local/bin/$BIN" --version)"
RETOUR
} > "$SAVE/retour-arriere.sh" || die "script de retour arrière impossible ; sauvegarde incomplète dans $SAVE"
sync -- "$SAVE/station.toml" "$SAVE/retour-arriere.sh" "$SAVE" || die "sauvegarde non synchronisée"

say "5. Installation (édition et configuration gardées)"
(cd "$HERE" && sudo bash install.sh --binary "./$BIN" ${INSTALL_OPTS[@]+"${INSTALL_OPTS[@]}"}) ||
	die "installation en échec ; retour arrière : sudo bash $SAVE/retour-arriere.sh"

say "6. Contrôle après redémarrage"
LISTEN="$(systemctl show rtkc-station -p Environment --value 2>/dev/null | tr ' ' '\n' | sed -n 's/^STATION_LISTEN=//p' | head -n1 || true)"
PORT="${LISTEN##*:}"
PORT="${PORT:-8080}"
ok=0
for _ in $(seq 1 30); do
  sleep 2
  if systemctl is-active --quiet rtkc-station && curl -fsS -m 3 "http://127.0.0.1:$PORT/health" >/dev/null 2>&1; then
    ok=1
    break
  fi
done
systemctl --no-pager --lines=8 status rtkc-station || true
ROLLBACK="sudo bash $SAVE/retour-arriere.sh"
[ "$ok" = 1 ] || die "le service ne répond pas sur le port $PORT ; retour arrière : $ROLLBACK"

say "Mise à jour faite : $(/usr/local/bin/$BIN --version)"
cat <<EOF

Page : http://$(hostname -I 2>/dev/null | awk '{print $1}'):$PORT  (Ctrl+Maj+R pour recharger)

Retour arrière, si besoin (programme, lanceur et service d'avant ; configuration gardée) :
  $ROLLBACK
Si un réglage nouveau a été enregistré depuis (l'ancien programme refuse alors la configuration
et rien n'est changé), remettre aussi le station.toml d'avant :
  $ROLLBACK --config
EOF

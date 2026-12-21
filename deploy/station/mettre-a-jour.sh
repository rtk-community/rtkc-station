#!/usr/bin/env bash
# Mise à jour d'une Station de RTK Community déjà en service avec ce paquet (binaires à côté de ce script).
# À lancer sur la station, par son propriétaire :
#
#   tar xzf rtkc-station-<version>-<cible>.tar.gz
#   cd rtkc-station-<version>-<cible> && bash mettre-a-jour.sh
#
# Ce que fait le script (rien d'autre) :
#   1. vérifie l'empreinte de l'archive si SHA256SUMS et l'archive sont à côté du dossier ;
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
# Option (aucune par défaut) :
#   --sans-pare-feu   transmis à install.sh : le pare-feu de la machine n'est ni téléchargé, ni
#                     posé, ni régénéré pendant la mise à jour (sans l'option, install.sh le pose
#                     comme à une installation : outil téléchargé, règles appliquées, question
#                     « Tout fonctionne ? » au terminal, retour en 2 min sans réponse).
#
# Une nouvelle installation, ou la reprise de RTKBase, passe par install.sh (voir son en-tête).
set -euo pipefail

say() { printf '\n== %s\n' "$*"; }
die() { printf '\nÉCHEC : %s\n' "$*" >&2; exit 1; }

INSTALL_OPTS=()
for a in "$@"; do
  case "$a" in
    --sans-pare-feu) INSTALL_OPTS+=(--sans-pare-feu) ;;
    *) die "option inconnue : $a (seule option : --sans-pare-feu)" ;;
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

say "1. Empreinte de l'archive"
if [ -f "$HERE/../SHA256SUMS" ] && [ -f "$HERE.tar.gz" ]; then
  (cd "$HERE/.." && sha256sum -c --ignore-missing SHA256SUMS) \
    || die "empreinte fausse : archive abîmée, ne pas installer"
else
  echo "(SHA256SUMS ou archive absents à côté du dossier : vérifiez l'empreinte avant de décompresser)"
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

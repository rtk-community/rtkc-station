#!/usr/bin/env bash
# Mise à jour d'une Station de RTK Community en service (Station ou ancienne Station Master) vers le
# programme unique de la Station C (une seule Station, AGENTS.md § 1). Paquet de la Station C :
#
#   tar xzf rtkc-station-c-<version>-<cible>.tar.gz
#   cd rtkc-station-c-<version>-<cible> && bash mettre-a-jour.sh
#
# Même voie que deploy/station/mettre-a-jour.sh (contrôle avant tout changement, copie de ce qui
# est en service, retour-arriere.sh à côté), avec le passage au programme unique :
#   1. vérifie l'empreinte de l'archive si SHA256SUMS et l'archive sont à côté du dossier ;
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
#                            programme unique (marque MARQUE ci-dessous) se met à jour sans elle.
#   --sans-pare-feu          transmis à install.sh (voir deploy/station/mettre-a-jour.sh).
#
# Essai de bout en bout : c_port/station-paquet/banc/unique.sh (dossiers temporaires, faux
# systemctl, sudo et runuser ; MAJ_RACINE, réservé à cet essai, préfixe les chemins du système).
set -euo pipefail

say() { printf '\n== %s\n' "$*"; }
die() { printf '\nÉCHEC : %s\n' "$*" >&2; exit 1; }

INSTALL_OPTS=()
VERS_UNIQUE=0
for a in "$@"; do
  case "$a" in
    --sans-pare-feu) INSTALL_OPTS+=(--sans-pare-feu) ;;
    --vers-programme-unique) VERS_UNIQUE=1 ;;
    *) die "option inconnue : $a (options : --vers-programme-unique, --sans-pare-feu)" ;;
  esac
done

R="${MAJ_RACINE:-}"
HERE="$(cd "$(dirname "$0")" && pwd)"
STAMP="$(date +%Y%m%d-%H%M)"
SAVE="" # Créé exclusivement après contrôle ; jamais une destination prévisible pour root.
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
  *"$MASTER_BIN"*) OLD_BIN=$MASTER_BIN; MASTER=1 ;;
  *rtkc-station*) OLD_BIN=$NEW_BIN; MASTER=0 ;;
  *) die "édition introuvable dans le service (ExecStart : ${EXEC:-vide})" ;;
esac
NEW="$HERE/$NEW_BIN"
[ -x "$NEW" ] && [ ! -L "$NEW" ] || die "$NEW_BIN absent du paquet"
echo "en service : $("$BINDIR/$OLD_BIN" --version 2>/dev/null || echo "$OLD_BIN, version inconnue")"
echo "nouvelle   : $("$NEW" --version) (programme unique)"
if [ "$MASTER" = 1 ]; then
  echo "ancienne Station Master : elle passe au programme unique en mode pro, sans rien perdre"
fi
if [ -f "$BINDIR/$OLD_BIN" ]; then
  echo "empreinte en service : $(sha256sum "$BINDIR/$OLD_BIN" | cut -d' ' -f1)"
fi
echo "empreinte nouvelle   : $(sha256sum "$NEW" | cut -d' ' -f1)"
if [ -f "$HERE/CONSTRUCTION" ]; then
  echo "paquet : $(head -n1 "$HERE/CONSTRUCTION"), $(sed -n 's/^commit : /commit /p' "$HERE/CONSTRUCTION" | head -n1)"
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

say "3. Configuration en service contrôlée par le nouveau programme"
# Sous le nom qu'il aura pour cette Station : rtkc-station-master pour une ancienne Master
# (provenance par le nom : mode pro, comme après l'étape 5), rtkc-station sinon.
CHK_BIN=$NEW_BIN
[ "$MASTER" = 1 ] && CHK_BIN=$MASTER_BIN
CHK=""
cleanup_chk() { [ -z "$CHK" ] || sudo rm -rf -- "$CHK"; }
trap cleanup_chk EXIT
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

MARQUE_AVANT=0
if [ -f "$MARQUE" ] && [ ! -L "$MARQUE" ]; then
  MARQUE_AVANT=1
  echo "paquet en service : programme unique ($(head -n1 -- "$MARQUE"))"
elif [ "$VERS_UNIQUE" != 1 ]; then
  say "Ce que ferait la mise à jour (rien n'a été changé)"
  echo "  - copie du programme en service, du lanceur, du service, de station.toml et de ce paquet,"
  echo "    avec un script de retour arrière, dans $HOME/station-avant-maj-$STAMP-…"
  if [ "$MASTER" = 1 ]; then
    echo "  - provenance « master » écrite dans $PROV (mode pro gardé)"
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
if [ -f "$BINDIR/$OLD_BIN" ]; then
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
mkdir -- "$SAVE/kit" && cp -a -- "$HERE/." "$SAVE/kit/" \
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
  if systemctl is-active --quiet rtkc-station && curl -fsS -m 3 "http://127.0.0.1:$PORT/health" >/dev/null 2>&1; then
    ok=1
    break
  fi
done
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
(cd "$HERE" && sudo bash install.sh --binary "./$NEW_BIN" --edition station ${INSTALL_OPTS[@]+"${INSTALL_OPTS[@]}"}) ||
	die "installation en échec ; retour arrière : $ROLLBACK"
if [ "$MASTER" = 1 ]; then
  # Commandes et scripts qui appellent rtkc-station-master : même programme, même mode.
  sudo ln -sfn -- "$NEW_BIN" "$BINDIR/$MASTER_BIN.lien" && sudo mv -fT -- "$BINDIR/$MASTER_BIN.lien" "$BINDIR/$MASTER_BIN" \
    || die "lien $MASTER_BIN impossible ; retour arrière : $ROLLBACK"
fi

# Marque du paquet unique (version du paquet), pour les mises à jour suivantes.
{ if [ -f "$HERE/CONSTRUCTION" ]; then head -n1 -- "$HERE/CONSTRUCTION"; else "$NEW" --version; fi; } \
  | sudo install -D -m 0644 /dev/stdin "$MARQUE" \
  || die "marque du programme unique non écrite ; retour arrière : $ROLLBACK"

say "7. Contrôle après redémarrage"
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
[ "$ok" = 1 ] || die "le service ne répond pas sur le port $PORT ; retour arrière : $ROLLBACK"
case "$(systemctl show rtkc-station -p ExecStart --value 2>/dev/null || true)" in
  *"$MASTER_BIN"*) die "le service lance encore $MASTER_BIN ; retour arrière : $ROLLBACK" ;;
esac

say "Mise à jour faite : $("$BINDIR/$NEW_BIN" --version)$([ "$MASTER" = 1 ] && echo ", mode pro gardé")"
cat <<EOF

Page : http://$(hostname -I 2>/dev/null | awk '{print $1}'):$PORT  (Ctrl+Maj+R pour recharger)

Retour arrière, si besoin (programme, lanceur, service et provenance d'avant ; configuration gardée) :
  $ROLLBACK
Si un réglage nouveau a été enregistré depuis (l'ancien programme refuse alors la configuration
et rien n'est changé), remettre aussi le station.toml d'avant :
  $ROLLBACK --config
EOF

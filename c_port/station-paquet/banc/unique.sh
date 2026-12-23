#!/usr/bin/env bash
# Essai de bout en bout du passage au programme unique (une seule Station), sans machine réelle :
# une installation de Station Master (ou Station) simulée dans un dossier temporaire, avec les
# programmes Rust d'origine (l'ancien programme en service), le vrai lanceur A/B
# (deploy/station/station-launcher.sh) et le vrai service (deploy/station/rtkc-station.service,
# chemins posés dans le dossier d'essai). Le paquet essayé est celui de la Station C :
# c_port/station-paquet/mettre-a-jour.sh avec le programme unique. Faux systemctl, sudo et runuser
# (ci-dessous) ; install.sh du paquet remplacé par un faux qui fait ce que fait --binary sur une
# Station déjà installée (programme, lanceur, ExecStart, redémarrage) : le vrai install.sh demande
# root et le vrai systemd, il n'est pas essayé ici. Réseau : 127.0.0.1 seulement (unshare -rn).
#
#   unshare -rn python3 -I station-miseenroute/banc/sans-reseau \
#     bash station-paquet/banc/unique.sh <programme C unique> <Rust rtkc-station> <Rust rtkc-station-master> \
#     <faux_recepteur>
#
# <faux_recepteur> : banc/faux_recepteur.c compilé (flux RTCM simulé sur 127.0.0.1:12001 et 12002,
# pour que /health réponde 200 comme sur une vraie Station dont le récepteur envoie).
#
# Vérifie, pour chaque cas : configuration, secrets et données octet pour octet (avant, après la
# mise à jour, après le retour arrière) ; service, programme, lien et provenance après la mise à
# jour ; programme, lanceur, service et provenance d'avant après le retour arrière.
# Variables lues dans les contrôles (chaînes passées à eval) : SC2034 sans objet.
# shellcheck disable=SC2034
set -uo pipefail
# 127.0.0.1 en direct, jamais par un mandataire du poste d'essai.
unset http_proxy https_proxy HTTP_PROXY HTTPS_PROXY all_proxy ALL_PROXY no_proxy NO_PROXY
CBIN="$(readlink -f "${1:?programme C unique}")"
RUST_STATION="$(readlink -f "${2:?Rust rtkc-station}")"
RUST_MASTER="$(readlink -f "${3:?Rust rtkc-station-master}")"
FR="$(readlink -f "${4:?faux_recepteur}")"
ICI="$(cd "$(dirname "$0")" && pwd)"
DEPOT="$(cd "$ICI/../../.." && pwd)"
ECHECS=0
CONTROLES=0
ok() { CONTROLES=$((CONTROLES + 1)); if eval "$1"; then :; else ECHECS=$((ECHECS + 1)); echo "ÉCHEC [$CAS] $2"; fi; }

T="$(mktemp -d "${TMPDIR:-/tmp}/station-unique.XXXXXXXX")"
trap 'arreter_tout; kill "${FRP[@]}" 2>/dev/null; [ "$ECHECS" = 0 ] && rm -rf -- "$T"' EXIT
FRP=()
for p in 12001 12002; do "$FR" rtcm "$p" "$p" 2>>"$T/faux-recepteurs.log" & FRP+=($!); done

# ---- faux outils du système ------------------------------------------------------------------
FAUX="$T/faux"
mkdir -p "$FAUX"
cat > "$FAUX/sudo" <<'EOF'
#!/usr/bin/env bash
exec "$@"
EOF
cat > "$FAUX/runuser" <<'EOF'
#!/usr/bin/env bash
# runuser -u <compte> -- commande… : le compte du service est le compte de l'essai.
[ "$1" = -u ] && shift 2
[ "${1:-}" = -- ] && shift
exec "$@"
EOF
cat > "$FAUX/systemctl" <<'EOF'
#!/usr/bin/env bash
# Faux systemctl de l'essai : service sous $MAJ_RACINE, lancé comme systemd le ferait (variables
# Environment= de l'unité, ExecStart tel quel, INVOCATION_ID posé ; STATION_UNIT_FILE désigne
# l'unité de l'essai, que le programme lirait à /etc/systemd/system).
# Variables lues dans les contrôles (chaînes passées à eval) : SC2034 sans objet.
# shellcheck disable=SC2034
set -uo pipefail
R="${MAJ_RACINE:?}"
ETAT="$R/run/faux-systemd"; mkdir -p "$ETAT"
args=(); quiet=0; value=0; prop=()
while [ $# -gt 0 ]; do
  case "$1" in
    --quiet|-q) quiet=1 ;; --value) value=1 ;; --no-pager|--lines=*|--full) ;;
    -p) prop+=("$2"); shift ;;
    *) args+=("$1") ;;
  esac; shift
done
verbe="${args[0]:-}"; nom="${args[1]:-rtkc-station}"; nom="${nom%.service}"
unite="$R/etc/systemd/system/$nom.service"
cle() { sed -n "s/^$1=//p" "$unite"; }
pid() { cat "$ETAT/$nom.pid" 2>/dev/null; }
vivant() { local p; p=$(pid) && [ -n "$p" ] && kill -0 "$p" 2>/dev/null && ! grep -q '^State:.*Z' "/proc/$p/status" 2>/dev/null; }
demarrer() {
  [ -f "$unite" ] || return 5
  local env=() exec
  while IFS= read -r l; do env+=("$l"); done < <(cle Environment)
  exec=$(cle ExecStart | tail -n1)
  # shellcheck disable=SC2086
  setsid env -i PATH="$PATH" HOME="$R/var" INVOCATION_ID=essai STATION_UNIT_FILE="$unite" "${env[@]}" \
    sh -c 'umask 077; cd /; exec "$@"' sh $exec >> "$R/journal-$nom.log" 2>&1 < /dev/null &
  echo $! > "$ETAT/$nom.pid"
}
arreter() {
  local p; p=$(pid) || return 0; [ -n "$p" ] || return 0
  kill "$p" 2>/dev/null
  for _ in $(seq 1 100); do kill -0 "$p" 2>/dev/null || break; sleep 0.1; done
  kill -9 "$p" 2>/dev/null; rm -f "$ETAT/$nom.pid"
}
case "$verbe" in
  cat) [ -f "$unite" ] || exit 1; cat "$unite" ;;
  show) for p in "${prop[@]}"; do
          case "$p" in
            Environment) v=$(cle Environment | tr '\n' ' ' | sed 's/ $//') ;;
            MainPID) v=$(vivant && pid || echo 0) ;;
            *) v=$(cle "$p" | tail -n1) ;;
          esac
          if [ "$value" = 1 ]; then echo "$v"; else echo "$p=$v"; fi
        done ;;
  is-active) if vivant; then [ "$quiet" = 1 ] || echo active; exit 0; fi; [ "$quiet" = 1 ] || echo inactive; exit 3 ;;
  daemon-reload) ;;
  start) demarrer ;;
  stop) arreter ;;
  restart) arreter; demarrer ;;
  status) if vivant; then echo "● $nom.service - actif, PID $(pid)"; else echo "● $nom.service - inactif"; exit 3; fi ;;
  *) echo "faux systemctl : $verbe" >&2; exit 1 ;;
esac
EOF
chmod 0755 "$FAUX"/*
export PATH="$FAUX:$PATH"

# Faux install.sh du paquet : ce que fait « install.sh --binary <prog> --edition <éd> » sur une
# Station déjà installée (programme, lanceur, ExecStart, redémarrage) ; il note ses arguments.
# Comme le vrai (ancienne_station_presente, ancienne_station_controler) : une ancienne installation
# à côté (ANCIEN, lu dans le vrai install.sh) et pas de --sans-reprise, il refuse sans rien changer.
ANCIEN="$(sed -n 's/^RTKC_ANCIEN_PREFIXE=//p' "$DEPOT/deploy/station/install.sh")"
[ -n "$ANCIEN" ] || { echo "ancien préfixe introuvable dans deploy/station/install.sh"; exit 1; }
export ANCIEN
FAUX_INSTALL='#!/usr/bin/env bash
set -euo pipefail
R="${MAJ_RACINE:?}"; HERE="$(cd "$(dirname "$0")" && pwd)"
printf "%s\n" "$*" > "$R/install-args"
BINARY=""; EDITION=""; SANS_REPRISE=0
while [ $# -gt 0 ]; do case "$1" in --binary) BINARY="$2"; shift ;; --edition) EDITION="$2"; shift ;; --sans-reprise) SANS_REPRISE=1 ;; esac; shift; done
A_UNIT="$R/etc/systemd/system/$ANCIEN-station.service"
if { [ -f "$A_UNIT" ] && [ ! -L "$A_UNIT" ]; } || [ -d "$R/etc/$ANCIEN-station" ] || [ -d "$R/var/lib/$ANCIEN-station" ]; then
  if [ "$SANS_REPRISE" != 1 ]; then
    echo "reprise impossible : $R/etc/$ANCIEN-station et $R/etc/rtkc-station existent tous les deux ; rien n a changé (à régler à la main)" >&2
    exit 1
  fi
fi
case "$EDITION" in station) BIN=rtkc-station ;; master) BIN=rtkc-station-master ;; *) exit 2 ;; esac
"$BINARY" --version >/dev/null
install -m 0755 "$BINARY" "$R/usr/local/bin/$BIN"
install -m 0755 "$HERE/station-launcher.sh" "$R/usr/local/libexec/rtkc/station-launcher.sh"
U="$R/etc/systemd/system/rtkc-station.service"
sed -e "s#^ExecStart=.*#ExecStart=$R/usr/local/libexec/rtkc/station-launcher.sh $R/usr/local/bin/$BIN#" "$U" > "$U.n"
mv -f "$U.n" "$U"
systemctl daemon-reload
systemctl restart rtkc-station'

PORT=18080
config_pro() { # deux récepteurs directs sur une chaîne : refusé en mode simple
  cat <<EOF
[station]
name = "Essai programme unique"

[api]
listen = "127.0.0.1:$PORT"

[[pipeline]]
id = "base"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:12001"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:12002"

[[pipeline.output]]
kind = "file"
dir = "archives"
EOF
}
config_simple() {
  cat <<EOF
[station]
name = "Essai programme unique"

[api]
listen = "127.0.0.1:$PORT"

[[pipeline]]
id = "base"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:12001"

[[pipeline.output]]
kind = "file"
dir = "archives"
EOF
}

arreter_tout() {
  for r in "$T"/cas-*/racine; do [ -d "$r" ] && MAJ_RACINE="$r" systemctl stop rtkc-station >/dev/null 2>&1; done
}

# Installation simulée : <édition> <provenance : absente|master|station|autre> <config>.
installer() {
  local edition="$1" prov="$2" conf="$3"
  C="$T/cas-$CAS"; R="$C/racine"
  mkdir -p "$R/usr/local/bin" "$R/usr/local/libexec/rtkc" "$R/etc/systemd/system" "$R/var/tmp" "$C/home"
  ETC="$R/etc/rtkc-station"; VAR="$R/var/lib/rtkc-station"
  mkdir -p "$ETC" "$VAR"; chmod 0750 "$ETC" "$VAR"; mkdir -m 0700 "$ETC/secrets"
  local bin=rtkc-station old="$RUST_STATION"
  [ "$edition" = master ] && { bin=rtkc-station-master; old="$RUST_MASTER"; }
  install -m 0755 "$old" "$R/usr/local/bin/$bin"
  install -m 0755 "$DEPOT/deploy/station/station-launcher.sh" "$R/usr/local/libexec/rtkc/station-launcher.sh"
  sed -e "s#/usr/local/libexec/rtkc/station-launcher.sh /usr/local/bin/@BIN@#$R/usr/local/libexec/rtkc/station-launcher.sh $R/usr/local/bin/$bin#" \
      -e "s#^Environment=STATION_CONFIG=.*#Environment=STATION_CONFIG=$ETC/station.toml#" \
      -e "s#^Environment=STATION_BASE_DIR=.*#Environment=STATION_BASE_DIR=$VAR\nEnvironment=STATION_LISTEN=127.0.0.1:$PORT#" \
      "$DEPOT/deploy/station/rtkc-station.service" > "$R/etc/systemd/system/rtkc-station.service"
  ( umask 077; "$conf" > "$ETC/station.toml"; printf 'secret-essai\n' > "$ETC/secrets/admin.hash"
    mkdir -p "$VAR/donnees-essai/2026-12-14"
    head -c 4096 /dev/urandom > "$VAR/donnees-essai/base-20261214.rtcm3"
    head -c 2048 /dev/urandom > "$VAR/donnees-essai/2026-12-14/base-00.ubx"
    printf '{"essai":true}\n' > "$VAR/reglages-essai.json" )
  case "$prov" in
    absente) ;;
    *) mkdir -m 0700 "$VAR/mode-transition"
       if [ "$prov" = autre ]; then printf 'pro\n'; else printf '%s\n' "$prov"; fi > "$VAR/mode-transition/legacy-edition"
       chmod 0600 "$VAR/mode-transition/legacy-edition" ;;
  esac
  # Paquet de la Station C (programme unique).
  K="$C/rtkc-station-c-essai"
  mkdir -p "$K"
  install -m 0755 "$CBIN" "$K/rtkc-station"
  install -m 0755 "$DEPOT/c_port/station-paquet/mettre-a-jour.sh" "$K/mettre-a-jour.sh"
  install -m 0755 "$DEPOT/deploy/station/station-launcher.sh" "$K/station-launcher.sh"
  install -m 0644 "$DEPOT/deploy/station/rtkc-station.service" "$K/rtkc-station.service"
  printf '%s\n' "$FAUX_INSTALL" > "$K/install.sh"
  printf 'Station de RTK Community, port C23 (essai)\ncommit : essai\n' > "$K/CONSTRUCTION"
  export MAJ_RACINE="$R" HOME="$C/home"
}

# Empreintes des fichiers de l'utilisateur (configuration, secrets, données), hors provenance.
# (Les fichiers RTCM que la station écrit en marche, sortie `archives`, n'en font pas partie.)
donnees() { (cd "$R/etc/rtkc-station" && find station.toml secrets -type f -print0 | sort -z | xargs -0 sha256sum)
            (cd "$R/var/lib/rtkc-station" && find donnees-essai reglages-essai.json -type f -print0 | sort -z | xargs -0 sha256sum); }
# Fichiers du système : programmes, lanceur, service.
systeme() { (cd "$R" && find usr/local/bin usr/local/libexec etc/systemd -print0 | sort -z |
             while IFS= read -r -d '' f; do
               if [ -L "$f" ]; then echo "l $f $(readlink "$f")"; elif [ -f "$f" ]; then echo "f $f $(stat -c %a "$f") $(sha256sum < "$f" | cut -c1-16)"; else echo "d $f"; fi
             done); }
prov() { cat "$R/var/lib/rtkc-station/mode-transition/legacy-edition" 2>/dev/null || echo "(absente)"; }
sante() { curl -fsS -m 3 "http://127.0.0.1:$PORT/health" >/dev/null 2>&1; }
attendre_sante() { for _ in $(seq 1 60); do sante && return 0; sleep 0.5; done; return 1; }

# Le paquet de l'essai est construit sur place, jamais publié : --paquet-non-publie (la signature
# de publication est essayée à part, cas 7 ci-dessous et deploy/station/test-signature-paquet.py).
mise_a_jour() { (cd "$K" && bash mettre-a-jour.sh --vers-programme-unique --paquet-non-publie) > "$C/maj.log" 2>&1; }
# Sans l'option : le script doit refuser (code 2) et ne rien changer.
mise_a_jour_sans_option() { (cd "$K" && bash mettre-a-jour.sh --paquet-non-publie) > "$C/maj.log" 2>&1; }
# Comme un paquet publié : sans dérogation, signature de publication exigée.
mise_a_jour_publiee() { (cd "$K" && bash mettre-a-jour.sh --vers-programme-unique) > "$C/maj.log" 2>&1; }
retour() { local s; s=$(ls -d "$HOME"/station-avant-maj-* 2>/dev/null | head -n1); [ -n "$s" ] || return 9
           bash "$s/retour-arriere.sh" > "$C/retour.log" 2>&1; }
sauvegarde() { ls -d "$HOME"/station-avant-maj-* 2>/dev/null | head -n1; }

# ---- 0. Sans --vers-programme-unique : refus, rien n'est changé (AGENTS § 13 de la mission) ---
for ed in master station; do
  CAS=sans-option-$ed
  if [ "$ed" = master ]; then installer master master config_pro; else installer station absente config_simple; fi
  D0="$(donnees)"; S0="$(systeme)"; P0="$(prov)"
  MAJ_RACINE="$R" systemctl start rtkc-station
  ok 'attendre_sante' "l'ancienne édition ($ed, Rust) démarre"
  P0="$(prov)"
  set +e; mise_a_jour_sans_option; rc=$?; set -e
  ok '[ "$rc" = 2 ]' "mise à jour sans l'option refusée (code 2, obtenu $rc)"
  ok 'grep -q "REFUS : passage" "$C/maj.log" && grep -q "Ce que ferait la mise à jour" "$C/maj.log"' "refus expliqué, ce qu'elle ferait affiché"
  ok '[ "$(systeme)" = "$S0" ] && [ "$(donnees)" = "$D0" ] && [ "$(prov)" = "$P0" ]' "rien n'a été changé (programmes, service, configuration, données, provenance)"
  ok '[ -z "$(sauvegarde)" ]' "aucune sauvegarde commencée"
  ok '[ -z "$(ls "$R/var/tmp")" ]' "dossier de contrôle effacé"
  ok 'attendre_sante' "l'ancienne édition répond toujours"
  MAJ_RACINE="$R" systemctl stop rtkc-station
done

# ---- 1. Station Master sans fichier de provenance (installée avant la PR #34) -----------------
CAS=master-sans-provenance
installer master absente config_pro
D0="$(donnees)"; S0="$(systeme)"
MAJ_RACINE="$R" systemctl start rtkc-station
ok 'attendre_sante' "l'ancienne Master (Rust) démarre"
ok '[ "$(prov)" = master ]' "l'ancienne Master (Rust) écrit sa provenance au démarrage"
# Master d'avant la PR #34 : pas encore de fichier de provenance (la mise à jour se fait service
# en marche, comme sur une vraie Station).
rm -f "$R/var/lib/rtkc-station/mode-transition/legacy-edition"
ok 'mise_a_jour' "mise à jour (journal : $C/maj.log)"
ok 'grep -q "ancienne Station Master" "$C/maj.log"' "Master reconnue par la mise à jour"
ok 'attendre_sante' "le programme unique répond"
ok '[ "$(prov)" = master ]' "provenance « master » écrite"
ok '[ "$(stat -c %a "$R/var/lib/rtkc-station/mode-transition/legacy-edition")" = 600 ]' "provenance en 0600"
ok '[ "$(stat -c %a "$R/var/lib/rtkc-station/mode-transition")" = 700 ]' "dossier de provenance en 0700"
ok 'grep -q "^ExecStart=.*/usr/local/bin/rtkc-station$" "$R/etc/systemd/system/rtkc-station.service"' "le service lance rtkc-station"
ok '! grep -q "^ExecStart=.*rtkc-station-master" "$R/etc/systemd/system/rtkc-station.service"' "plus de « rtkc-station-master » dans le service"
ok 'cmp -s "$CBIN" "$R/usr/local/bin/rtkc-station"' "programme unique installé"
ok '[ "$(readlink "$R/usr/local/bin/rtkc-station-master")" = rtkc-station ]' "rtkc-station-master : lien vers le programme unique"
ok 'grep -q -- "--binary ./rtkc-station --edition station" "$R/install-args"' "install.sh appelé pour le programme unique"
ok '! grep -q -- "--sans-reprise" "$R/install-args"' "--sans-reprise jamais ajoutée d'office"
ok '[ "$(donnees)" = "$D0" ]' "configuration, secrets et données intacts après la mise à jour"
ok 'STATION_BASE_DIR="$R/var/lib/rtkc-station" "$R/usr/local/bin/rtkc-station" --config "$R/etc/rtkc-station/station.toml" --check >/dev/null' \
   "configuration pro acceptée par le programme unique (provenance)"
ok '"$R/usr/local/bin/rtkc-station-master" --version | grep -q "^Station de RTK Community Master "' "--version sous l'ancien nom (compatibilité)"
ok '"$R/usr/local/bin/rtkc-station" --version | grep -q "^Station de RTK Community [0-9]"' "--version : un seul nom"
SV="$(sauvegarde)"
ok 'cmp -s "$RUST_MASTER" "$SV/rtkc-station-master"' "ancien programme gardé"
ok 'grep -q "^ExecStart=.*/usr/local/bin/rtkc-station-master$" "$SV/rtkc-station.service"' "ancien service gardé"
ok 'cmp -s "$SV/station.toml" "$R/etc/rtkc-station/station.toml"' "station.toml gardé"
ok 'retour' "retour arrière (journal : $C/retour.log)"
ok 'attendre_sante' "l'ancienne Master répond après le retour"
ok '[ "$(systeme)" = "$S0" ]' "programme, lanceur et service d'avant remis (octet pour octet)"
ok '[ "$(donnees)" = "$D0" ]' "configuration, secrets et données intacts après le retour"
ok '[ "$(prov)" = master ]' "provenance : effacée par le retour, réécrite « master » par l'ancienne Master"
MAJ_RACINE="$R" systemctl stop rtkc-station

# ---- 2. Station (mode simple), provenance absente -------------------------------------------
CAS=station
installer station absente config_simple
D0="$(donnees)"; S0="$(systeme)"
MAJ_RACINE="$R" systemctl start rtkc-station; attendre_sante >/dev/null
rm -f "$R/var/lib/rtkc-station/mode-transition/legacy-edition"
ok 'mise_a_jour' "mise à jour (journal : $C/maj.log)"
ok 'attendre_sante' "le programme unique répond"
ok '! grep -q "ancienne Station Master" "$C/maj.log"' "pas de passage Master"
ok '[ ! -e "$R/usr/local/bin/rtkc-station-master" ]' "pas de lien rtkc-station-master"
ok 'cmp -s "$CBIN" "$R/usr/local/bin/rtkc-station"' "programme unique installé"
ok '[ "$(prov)" = station ]' "provenance « station » écrite par le programme unique"
ok '[ "$(donnees)" = "$D0" ]' "configuration, secrets et données intacts après la mise à jour"
config_pro > "$C/pro.toml"
ok 'STATION_BASE_DIR="$R/var/lib/rtkc-station" "$R/usr/local/bin/rtkc-station" --config "$C/pro.toml" --check >/dev/null' \
   "deuxième récepteur ajouté : mode pro automatique"
ok 'retour' "retour arrière (journal : $C/retour.log)"
ok 'attendre_sante' "l'ancienne Station répond après le retour"
ok '[ "$(systeme)" = "$S0" ]' "programme, lanceur et service d'avant remis"
ok '[ "$(donnees)" = "$D0" ]' "données intactes après le retour"
MAJ_RACINE="$R" systemctl stop rtkc-station

# ---- 3. Master dont la provenance dit « station » (passée de Station à Master) ---------------
CAS=master-provenance-station
installer master station config_pro
D0="$(donnees)"; S0="$(systeme)"
ok 'mise_a_jour' "mise à jour (journal : $C/maj.log)"
ok 'attendre_sante' "le programme unique répond (mode pro gardé)"
ok '[ "$(prov)" = master ]' "provenance corrigée en « master »"
ok '[ "$(donnees)" = "$D0" ]' "données intactes après la mise à jour"
ok 'retour' "retour arrière (journal : $C/retour.log)"
ok 'attendre_sante' "l'ancienne Master répond après le retour"
ok '[ "$(prov)" = station ]' "provenance d'avant (« station ») remise"
ok '[ "$(systeme)" = "$S0" ]' "programme, lanceur et service d'avant remis"
ok '[ "$(donnees)" = "$D0" ]' "données intactes après le retour"
MAJ_RACINE="$R" systemctl stop rtkc-station

# ---- 4. Provenance au contenu inattendu : refus, rien n'est changé ---------------------------
CAS=provenance-illisible
installer master autre config_pro
D0="$(donnees)"; S0="$(systeme)"; P0="$(prov)"
ok '! mise_a_jour' "mise à jour refusée"
ok 'grep -q "contenu inattendu" "$C/maj.log"' "raison donnée"
ok '[ "$(systeme)" = "$S0" ] && [ "$(donnees)" = "$D0" ] && [ "$(prov)" = "$P0" ]' "rien n'a été changé"
ok '[ -z "$(sauvegarde)" ]' "aucune sauvegarde commencée"

# ---- 5. Configuration refusée par le nouveau programme : rien n'est changé -------------------
CAS=configuration-refusee
installer master absente config_pro
printf '\n[[pipeline]]\nid = "base"\n' >> "$R/etc/rtkc-station/station.toml" # chaîne en double
D0="$(donnees)"; S0="$(systeme)"
ok '! mise_a_jour' "mise à jour refusée"
ok 'grep -q "refuse la configuration" "$C/maj.log"' "raison donnée"
ok '[ "$(systeme)" = "$S0" ] && [ "$(donnees)" = "$D0" ] && [ "$(prov)" = "(absente)" ]' "rien n'a été changé"

# ---- 6. Déjà au programme unique : la mise à jour suivante n'a pas besoin de l'option --------
CAS=unique-vers-unique
installer station absente config_simple
MAJ_RACINE="$R" systemctl start rtkc-station; attendre_sante >/dev/null
ok 'mise_a_jour' "passage au programme unique (avec l'option)"
ok '[ -f "$R/usr/local/libexec/rtkc/programme-unique" ]' "marque du programme unique posée"
ok 'attendre_sante' "le programme unique répond"
rm -rf "$C/home"/station-avant-maj-*
ok 'mise_a_jour_sans_option' "mise à jour suivante sans l'option acceptée (journal : $C/maj.log)"
ok 'grep -q "paquet en service : programme unique" "$C/maj.log"' "paquet unique reconnu"
ok 'attendre_sante' "le programme unique répond après la deuxième mise à jour"
ok 'retour' "retour arrière de la deuxième mise à jour"
ok '[ -f "$R/usr/local/libexec/rtkc/programme-unique" ]' "marque gardée (retour vers le programme unique)"
MAJ_RACINE="$R" systemctl stop rtkc-station

# ---- 7. Paquet publié : signature de publication exigée ---------------------------------------
# Clés jetables, créées ici et effacées avant la fin du cas ; la clé publique jetable est mise
# dans la copie de mettre-a-jour.sh du paquet, comme le sera la vraie clé de publication.
CAS=paquet-publie
installer station absente config_simple
D0="$(donnees)"; S0="$(systeme)"
MAJ_RACINE="$R" systemctl start rtkc-station; attendre_sante >/dev/null
P0="$(prov)"
SIGNER="$DEPOT/tools/signature_publication.py"
ok '[ "$(grep -c "^CLE_PUBLICATION=\"[^\"]*\"$" "$K/mettre-a-jour.sh")" = 1 ]' "une seule ligne de clé dans le script"
sed -i "s#^CLE_PUBLICATION=.*#CLE_PUBLICATION=\"\"#" "$K/mettre-a-jour.sh"
ok 'mise_a_jour_publiee; [ $? = 1 ]' "script sans clé de publication : paquet publié refusé"
ok 'grep -q "ne porte pas de clé de publication" "$C/maj.log" && grep -q -- "--paquet-non-publie" "$C/maj.log"' "raison donnée, dérogation nommée"
( umask 077; openssl genpkey -algorithm ed25519 -out "$C/cle-a.pem"; openssl genpkey -algorithm ed25519 -out "$C/cle-b.pem" ) 2>/dev/null
PUB_A="$(python3 -I "$SIGNER" cle-publique --cle-privee "$C/cle-a.pem")"
sed -i "s#^CLE_PUBLICATION=.*#CLE_PUBLICATION=\"$PUB_A\"#" "$K/mettre-a-jour.sh"
tar -C "$C" -czf "$C/rtkc-station-c-essai.tar.gz" rtkc-station-c-essai
(cd "$C" && sha256sum rtkc-station-c-essai.tar.gz > SHA256SUMS)
ok '! mise_a_jour_publiee' "signature absente : refus"
ok 'grep -q "signature absente" "$C/maj.log"' "raison donnée (signature absente)"
python3 -I "$SIGNER" signer --cle-privee "$C/cle-b.pem" --fichier "$C/SHA256SUMS" --sortie "$C/SHA256SUMS.sig" >/dev/null
ok '! mise_a_jour_publiee' "signature d'une autre clé : refus"
ok 'grep -q "signature fausse" "$C/maj.log"' "raison donnée (signature fausse)"
python3 -I "$SIGNER" signer --cle-privee "$C/cle-a.pem" --fichier "$C/SHA256SUMS" --sortie "$C/SHA256SUMS.sig" >/dev/null
rm -f "$C/cle-a.pem" "$C/cle-b.pem"
printf 'x' >> "$C/rtkc-station-c-essai.tar.gz"
ok '! mise_a_jour_publiee' "archive modifiée après la signature : refus"
ok 'grep -q "empreinte SHA-256 fausse" "$C/maj.log"' "raison donnée (empreinte fausse)"
ok '[ "$(systeme)" = "$S0" ] && [ "$(donnees)" = "$D0" ] && [ "$(prov)" = "$P0" ]' "après les quatre refus, rien n'a été changé"
ok '[ -z "$(sauvegarde)" ]' "aucune sauvegarde commencée"
ok 'attendre_sante' "l'ancienne Station répond toujours"
# Ce que ferait quelqu'un qui tient le lieu de téléchargement sans la clé privée : autre paquet,
# SHA256SUMS refait pour lui, signature d'origine laissée.
S_SIGNE="$(cat "$C/SHA256SUMS")"
printf 'fichier ajouté après la signature\n' > "$K/AJOUT"
tar -C "$C" -czf "$C/rtkc-station-c-essai.tar.gz" rtkc-station-c-essai
(cd "$C" && sha256sum rtkc-station-c-essai.tar.gz > SHA256SUMS)
ok '[ "$(cat "$C/SHA256SUMS")" != "$S_SIGNE" ]' "le paquet remplacé a une autre empreinte"
ok '! mise_a_jour_publiee' "paquet remplacé et SHA256SUMS refait sans la clé privée : refus"
ok 'grep -q "signature fausse" "$C/maj.log"' "raison donnée (signature fausse)"
ok '[ "$(systeme)" = "$S0" ] && [ "$(donnees)" = "$D0" ] && [ -z "$(sauvegarde)" ]' "rien n'a été changé"
rm -f "$K/AJOUT"
( umask 077; openssl genpkey -algorithm ed25519 -out "$C/cle-c.pem" ) 2>/dev/null
PUB_C="$(python3 -I "$SIGNER" cle-publique --cle-privee "$C/cle-c.pem")"
sed -i "s#^CLE_PUBLICATION=.*#CLE_PUBLICATION=\"$PUB_C\"#" "$K/mettre-a-jour.sh"
tar -C "$C" -czf "$C/rtkc-station-c-essai.tar.gz" rtkc-station-c-essai
(cd "$C" && sha256sum rtkc-station-c-essai.tar.gz > SHA256SUMS)
python3 -I "$SIGNER" signer --cle-privee "$C/cle-c.pem" --fichier "$C/SHA256SUMS" --sortie "$C/SHA256SUMS.sig" >/dev/null
rm -f "$C/cle-c.pem"
# Archive, SHA256SUMS et signature authentiques, mais le programme du dossier décompressé n'est
# plus celui de l'archive (dossier venu d'ailleurs, ou modifié depuis) : refus à l'étape 1, le
# programme du dossier n'est ni lancé ni installé.
cp -p "$K/rtkc-station" "$C/programme-du-paquet"
printf '\n# modifié après la décompression\n' >> "$K/rtkc-station"
ok '! mise_a_jour_publiee' "programme du dossier modifié, archive et signature intactes : refus"
ok 'grep -q "signature de publication vérifiée" "$C/maj.log" && grep -q "rtkc-station : le fichier de ce dossier n.est pas celui de l.archive vérifiée" "$C/maj.log"' "raison donnée (dossier différent de l'archive vérifiée)"
ok '! grep -q "== 2\." "$C/maj.log"' "arrêt à l'étape 1"
ok '[ "$(systeme)" = "$S0" ] && [ "$(donnees)" = "$D0" ] && [ -z "$(sauvegarde)" ]' "rien n'a été changé"
install -m 0755 "$C/programme-du-paquet" "$K/rtkc-station"
ok 'mise_a_jour_publiee' "bonne signature : mise à jour faite (journal : $C/maj.log)"
ok 'grep -q "la suite prend ses fichiers dans l.archive" "$C/maj.log"' "fichiers pris dans l'archive vérifiée, dit dans le journal"
ok 'cmp -s "$CBIN" "$(sauvegarde)/kit/rtkc-station" && [ -f "$(sauvegarde)/kit/install.sh" ]' "copie du paquet gardée : celle de l'archive vérifiée"
ok 'grep -q "signature de publication vérifiée (clé $PUB_C), empreinte de rtkc-station-c-essai.tar.gz vérifiée" "$C/maj.log"' "signature et empreinte vérifiées, dit dans le journal"
ok 'attendre_sante' "le programme unique répond"
ok 'cmp -s "$CBIN" "$R/usr/local/bin/rtkc-station"' "programme unique installé"
ok '[ "$(donnees)" = "$D0" ]' "configuration, secrets et données intacts après la mise à jour"
ok '[ -z "$(ls "$C"/*.pem 2>/dev/null)" ]' "clés jetables effacées"
MAJ_RACINE="$R" systemctl stop rtkc-station

# ---- 8. Station installée à côté d'une ancienne installation (--sans-reprise) -----------------
# Anciens dossiers et ancien service encore là, ancienne Station arrêtée et désactivée. install.sh
# voudrait la reprendre et refuserait. Sans --sans-reprise : arrêt avant l'étape 1, rien n'est
# créé. Avec : l'option arrive à install.sh, l'ancienne installation n'est pas touchée.
CAS=a-cote-ancienne
installer station absente config_simple
MAJ_RACINE="$R" systemctl start rtkc-station; attendre_sante >/dev/null
ok 'mise_a_jour' "passage au programme unique, avant de poser l'ancienne installation à côté"
ok 'attendre_sante' "le programme unique répond"
rm -rf "$C/home"/station-avant-maj-* "$R/install-args"
# Le faux install.sh écrit le service sous le masque 077 de mettre-a-jour.sh ; le vrai le pose en
# 0644, et le retour arrière aussi : droits du vrai, pour comparer l'avant et l'après.
chmod 0644 "$R/etc/systemd/system/rtkc-station.service"
A_ETC="$R/etc/$ANCIEN-station"; A_VAR="$R/var/lib/$ANCIEN-station"; A_UNIT="$R/etc/systemd/system/$ANCIEN-station.service"
mkdir -p "$A_ETC" "$A_VAR/bin"
printf '[api]\nlisten = "0.0.0.0:8081"\n' > "$A_ETC/station.toml"
printf '{}\n' > "$A_VAR/bin/previous.json"
printf '[Service]\nExecStart=/usr/local/bin/%s-station\n' "$ANCIEN" > "$A_UNIT"
anciens() { (cd "$R" && find "etc/$ANCIEN-station" "var/lib/$ANCIEN-station" "etc/systemd/system/$ANCIEN-station.service" -print0 | sort -z |
             while IFS= read -r -d '' f; do
               if [ -L "$f" ]; then echo "l $f $(readlink "$f")"; elif [ -f "$f" ]; then echo "f $f $(stat -c '%a %Y' "$f") $(sha256sum < "$f" | cut -c1-16)"; else echo "d $f $(stat -c '%a %Y' "$f")"; fi
             done); }
maj_a_cote() { (cd "$K" && bash mettre-a-jour.sh --paquet-non-publie "$@") > "$C/maj.log" 2>&1; }
D0="$(donnees)"; S0="$(systeme)"; P0="$(prov)"; A0="$(anciens)"
set +e; maj_a_cote --sans-pare-feu; rc=$?; set -e
ok '[ "$rc" = 1 ]' "sans --sans-reprise : mise à jour arrêtée (code 1, obtenu $rc ; journal : $C/maj.log)"
ok 'grep -q "ÉCHEC : une ancienne installation est encore présente à côté de cette Station" "$C/maj.log"' "raison donnée"
ok 'grep -q -- "--sans-reprise" "$C/maj.log" && grep -q "rien n.a changé" "$C/maj.log"' "option nommée, « rien n'a changé » dit"
ok 'grep -q "systemctl is-active $ANCIEN-station" "$C/maj.log" && grep -q "systemctl is-enabled $ANCIEN-station" "$C/maj.log"' "les deux commandes qui contrôlent la condition sont données"
ok '! grep -q "^== " "$C/maj.log"' "arrêt avant l'étape 1 (aucune étape commencée)"
ok '! grep -q "retour arrière" "$C/maj.log"' "aucun retour arrière proposé"
ok '[ -z "$(sauvegarde)" ]' "aucune sauvegarde créée"
ok '[ ! -e "$R/install-args" ]' "install.sh jamais appelé"
ok '[ -z "$(ls "$R/var/tmp")" ]' "aucun dossier de contrôle créé"
ok '[ "$(systeme)" = "$S0" ] && [ "$(donnees)" = "$D0" ] && [ "$(prov)" = "$P0" ]' "rien n'a été changé (programmes, service, configuration, données, provenance)"
ok '[ "$(anciens)" = "$A0" ]' "ancienne installation intacte"
ok 'attendre_sante' "la Station répond toujours"
# Même détection qu'install.sh : un lien vers un dossier compte comme le dossier.
mv "$A_ETC" "$C/ancien-etc"; mv "$A_VAR" "$C/ancien-var"; mv "$A_UNIT" "$C/ancien-unit"
ln -s "$C/ancien-etc" "$A_ETC"
set +e; maj_a_cote --sans-pare-feu; rc=$?; set -e
ok '[ "$rc" = 1 ] && grep -q -- "--sans-reprise" "$C/maj.log" && ! grep -q "^== " "$C/maj.log"' "ancien dossier en lien vers un dossier : même arrêt avant l'étape 1"
ok '[ -z "$(sauvegarde)" ] && [ ! -e "$R/install-args" ]' "aucune sauvegarde, install.sh jamais appelé"
rm "$A_ETC"; mv "$C/ancien-etc" "$A_ETC"; mv "$C/ancien-var" "$A_VAR"; mv "$C/ancien-unit" "$A_UNIT"
ok '[ "$(anciens)" = "$A0" ]' "ancienne installation remise comme avant pour la suite de l'essai"
# Avec l'option, donnée avant --sans-pare-feu : install.sh la reçoit, en dernier.
ok 'maj_a_cote --sans-reprise --sans-pare-feu' "avec --sans-reprise : mise à jour faite (journal : $C/maj.log)"
ok '[ "$(cat "$R/install-args")" = "--binary ./rtkc-station --edition station --sans-pare-feu --sans-reprise" ]' "install.sh reçoit --sans-reprise (reçu : $(cat "$R/install-args" 2>/dev/null))"
ok 'attendre_sante' "le programme unique répond"
ok '[ -n "$(sauvegarde)" ]' "sauvegarde créée"
ok '[ "$(donnees)" = "$D0" ]' "configuration, secrets et données intacts après la mise à jour"
ok '[ "$(anciens)" = "$A0" ]' "ancienne installation intacte après la mise à jour"
ok 'retour' "retour arrière (journal : $C/retour.log)"
ok 'attendre_sante' "la Station répond après le retour"
ok '[ "$(systeme)" = "$S0" ] && [ "$(donnees)" = "$D0" ]' "programme, lanceur, service et données d'avant"
ok '[ "$(anciens)" = "$A0" ]' "ancienne installation intacte après le retour"
MAJ_RACINE="$R" systemctl stop rtkc-station

echo "banc programme unique (mettre-a-jour.sh, retour-arriere.sh) : $CONTROLES contrôles, $ECHECS échecs"
[ "$ECHECS" = 0 ]

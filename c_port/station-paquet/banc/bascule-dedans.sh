#!/usr/bin/env bash
# Banc de bascule, partie qui tourne DANS le conteneur Debian 13 d'essai (lancé par bascule.sh) :
#   1. station « comme le poste d’essai » : Station Rust Master installée par install.sh (lanceur, service),
#      configuration du genre du poste d’essai (essai-station.sh), faux récepteurs et faux caster ;
#   2. refus : un paquet dont le programme ne se lance pas ici ; rien ne doit changer ;
#   3. mise à jour vers la Station C par mettre-a-jour.sh du paquet C ; flux, 5016, RINEX ;
#   4. retour arrière par retour-arriere.sh : programme, lanceur et service Rust d'avant ;
#      flux de nouveau.
# Entrées (montées en lecture seule) : /banc (ce dossier), /entrees/rust/rtkc-station-master,
# /entrees/paquets/{SHA256SUMS,*.tar.gz}, /entrees/depot (deploy/station du commit essayé).
# Paquets construits sur place, jamais publiés : mettre-a-jour.sh est lancé avec --paquet-non-publie
# (empreinte contrôlée, pas de signature ; la signature est essayée par banc/unique.sh, cas 7, et
# par deploy/station/test-signature-paquet.py).
set -euo pipefail
B=/banc
E=/srv/essai
ok() { printf '\n[OK] %s\n' "$*"; }
ko() { printf '\n[ÉCHEC] %s\n' "$*"; exit 1; }
etape() { printf '\n======== %s (%s UTC)\n' "$*" "$(date -u +%H:%M:%S)"; }
empreintes() {
  sha256sum /usr/local/bin/rtkc-station-master /usr/local/libexec/rtkc/station-launcher.sh \
    /etc/systemd/system/rtkc-station.service /etc/rtkc-station/station.toml | sed 's#  # #'
}
programme_en_marche() { # empreinte du programme qui tourne réellement (PID du service)
  local p; p=$(systemctl show rtkc-station -p MainPID --value)
  # Lu sous le compte du service : root du conteneur n'a pas CAP_SYS_PTRACE.
  [ "$p" -gt 0 ] && runuser -u rtkc -- sha256sum "/proc/$p/exe" | cut -d' ' -f1
}
attendre_api() {
  for _ in $(seq 1 60); do curl -fsS -m 2 -o /dev/null http://127.0.0.1:8080/health && return 0; sleep 1; done
  return 1
}

etape "0. Outils du conteneur"
export DEBIAN_FRONTEND=noninteractive
APT=(apt-get -qq)
# Poste d'essai derrière un proxy à réécriture TLS : son AC, montée par bascule.sh.
[ -f /etc/ssl/ac-proxy.crt ] && APT+=(-o Acquire::https::CaInfo=/etc/ssl/ac-proxy.crt)
"${APT[@]}" update >/dev/null && "${APT[@]}" install -y curl python3 file procps >/dev/null
install -m 0755 "$B/faux-systemctl" /usr/bin/systemctl
printf '#!/bin/sh\nexec "$@"\n' > /usr/bin/sudo && chmod 0755 /usr/bin/sudo
mkdir -p /run/systemd/system

etape "1. Station Rust Master installée comme sur le poste d’essai"
API_PORT=8080 bash "$B/essai-station.sh" prepare "$E" >/dev/null
bash "$B/essai-station.sh" pairs "$E" /entrees/faux_recepteur >/dev/null
# Comme après la reprise de RTKBase : compte du service, configuration et secrets à lui.
useradd --system --home-dir /var/lib/rtkc-station --no-create-home --shell /usr/sbin/nologin rtkc
install -d -m 0750 -o rtkc -g rtkc /etc/rtkc-station
install -d -m 0700 -o rtkc -g rtkc /etc/rtkc-station/secrets
install -m 0600 -o rtkc -g rtkc "$E/etc/station.toml" /etc/rtkc-station/station.toml
for f in "$E"/etc/secrets/*; do install -m 0600 -o rtkc -g rtkc "$f" /etc/rtkc-station/secrets/; done
chown -R rtkc:rtkc "$E/var"
RUST=/entrees/rust/rtkc-station-master
(cd /entrees/depot/deploy/station && bash install.sh --edition master --binary "$RUST" --yes --sans-pare-feu) > /var/log/install-rust.log 2>&1 \
  || { tail -20 /var/log/install-rust.log; ko "install.sh de la Station Rust"; }
systemctl restart rtkc-station
attendre_api || ko "la Station Rust ne répond pas"
sleep 70
bash "$B/essai-station.sh" verifie "$E" 8080 || ko "flux de la Station Rust"
AVANT=$(empreintes); echo "$AVANT"
RUST_SHA=$(sha256sum "$RUST" | cut -d' ' -f1)
[ "$(programme_en_marche)" = "$RUST_SHA" ] || ko "le programme en marche n'est pas la Station Rust"
ok "la Station Rust tourne (PID $(systemctl show rtkc-station -p MainPID --value))"

etape "2. Refus : paquet dont le programme ne se lance pas ici (aarch64 sur x86_64)"
mkdir -p /root/refus && cd /root/refus
cp /entrees/paquets/SHA256SUMS /entrees/paquets/*aarch64*.tar.gz .
tar xzf ./*aarch64*.tar.gz
PID0=$(systemctl show rtkc-station -p MainPID --value)
if (cd rtkc-station-c-*-aarch64-unknown-linux-musl && bash mettre-a-jour.sh --sans-pare-feu --paquet-non-publie) > /var/log/refus.log 2>&1; then
  cat /var/log/refus.log; ko "mettre-a-jour.sh aurait dû refuser"
fi
tail -n 3 /var/log/refus.log
[ "$(empreintes)" = "$AVANT" ] || ko "un fichier a changé malgré le refus"
[ "$(systemctl show rtkc-station -p MainPID --value)" = "$PID0" ] || ko "le service a redémarré malgré le refus"
ls -d /root/station-avant-maj-* 2>/dev/null && ko "copie créée malgré le refus"
ok "refusé avant tout changement : programme, lanceur, service, station.toml et PID inchangés"

etape "3. Mise à jour vers la Station C (mettre-a-jour.sh du paquet C)"
mkdir -p /root/maj && cd /root/maj
cp /entrees/paquets/SHA256SUMS /entrees/paquets/*x86_64*.tar.gz .
sha256sum -c --ignore-missing SHA256SUMS
tar xzf ./*x86_64*.tar.gz
cd rtkc-station-c-*-x86_64-unknown-linux-musl
C_SHA=$(sha256sum rtkc-station-master | cut -d' ' -f1)
T0=$(date +%s.%N)
bash mettre-a-jour.sh --sans-pare-feu --paquet-non-publie 2>&1 | tee /var/log/maj.log
T1=$(date +%s.%N)
grep -q "Mise à jour faite" /var/log/maj.log || ko "mise à jour non faite"
[ ! -e /usr/local/sbin/rtkc-pare-feu ] || ko "pare-feu posé malgré --sans-pare-feu"
APRES=$(empreintes); echo "$APRES"
[ "$(programme_en_marche)" = "$C_SHA" ] || ko "le programme en marche n'est pas la Station C"
[ "$(echo "$APRES" | grep station.toml)" = "$(echo "$AVANT" | grep station.toml)" ] || ko "station.toml modifié"
ok "la Station C tourne (PID $(systemctl show rtkc-station -p MainPID --value)) ; station.toml inchangé ; mettre-a-jour.sh en $(python3 -c "print(round($T1-$T0,1))") s"
sleep 70
bash "$B/essai-station.sh" verifie "$E" 8080 || ko "flux de la Station C"
grep -E '^(nouvelle|en service|empreinte|paquet)' /var/log/maj.log
SAVE=$(ls -d /root/station-avant-maj-*)
ls -la "$SAVE"

etape "4. Retour arrière vers la Station Rust (retour-arriere.sh, une commande)"
bash "$SAVE/retour-arriere.sh" 2>&1 | tail -n 3
[ "$(empreintes)" = "$AVANT" ] || { empreintes; ko "programme, lanceur, service ou station.toml différents d'avant"; }
[ "$(programme_en_marche)" = "$RUST_SHA" ] || ko "le programme en marche n'est pas la Station Rust"
ok "retour fait : programme, lanceur, service et station.toml identiques à l'état d'avant (empreintes)"
sleep 70
bash "$B/essai-station.sh" verifie "$E" 8080 || ko "flux de la Station Rust après le retour"
grep -ciE 'panic|code 78|station-launcher:' /var/log/rtkc-station.log || true
printf '\nBASCULE : TOUT EST BON\n'

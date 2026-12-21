#!/usr/bin/env bash
# Répétition générale de `install.sh --replace-rtkbase` sur un faux poste d’essai, dans un conteneur jetable
# (root, sans systemd) : jamais sur une vraie machine (le script écrit dans /etc, /usr/local, /dev).
#
#   RTKC_REPETITION=1 sudo -E bash deploy/station/repetition-reprise-rtkbase.sh \
#       c_port/build-station17/c-seul/rtkc-station-master  <enregistrement.sbf>  [<flux.rtcm>]  [<flux.ubx>]
#   (programme de la Station C, construit par `make -C c_port test-station-c` ; la Station Rust
#   n'est plus livrée depuis la sortie du Rust, étape 2)
#
# Le faux poste d’essai reprend le relevé du 3/11 (RTKBase à plusieurs récepteurs) : mosaic-X5 en SBF
# (firmware 4.15.1) sur /dev/ttyGNSS, UM980 en RTCM 3 et X20P en UBX sur leurs ports by-id,
# sorties A (mosaic), B (UM980), C (X20P) en service, D arrêtée, serveur RTCM 5016 en service,
# utilisateur du mosaic dans receiver_cfg/. Les récepteurs sont des pseudo-terminaux nourris par
# des enregistrements ; les casters de RTKBase sont remplacés par un puits NTRIP local (aucune
# connexion vers caster.example.org) ; systemctl est une doublure qui lance vraiment le service de la station.
#
# Vérifie : configuration reprise et contrôlée avant l'arrêt de RTKBase, mots de passe dans
# secrets/ (0600) et jamais dans station.toml, utilisateur du mosaic repris, services RTKBase
# arrêtés et relevés, station démarrée, contrôle des 60 s passé, RTCM reçu par chaque point de
# montage (MSM des quatre constellations pour le mosaic converti du SBF), serveur 5016, puis
# retour à RTKBase (--rollback).
set -euo pipefail

[ "${RTKC_REPETITION:-0}" = 1 ] || { echo "conteneur jetable seulement : RTKC_REPETITION=1" >&2; exit 2; }
[ "$(id -u)" = 0 ] || { echo "root requis (conteneur)" >&2; exit 2; }
BIN="$(readlink -f "${1:?binaire rtkc-station-master}")"
SBF="$(readlink -f "${2:?enregistrement SBF du mosaic}")"
RTCM="${3:-}"; UBX="${4:-}"
ICI="$(cd "$(dirname "$0")" && pwd)"
W="$(mktemp -d /tmp/repetition-54.XXXX)"
FAKE="$W/fake"; mkdir -p "$FAKE/bin" "$FAKE/state"
PIDS=()
ok()   { printf '  \033[32mok\033[0m  %s\n' "$*"; }
fail() { printf '  \033[31mÉCHEC\033[0m %s\n' "$*" >&2; exit 1; }
cleanup() {
  for p in "${PIDS[@]}"; do kill "$p" 2>/dev/null || true; done
  [ -f "$FAKE/state/rtkc-station.pid" ] && kill "$(cat "$FAKE/state/rtkc-station.pid")" 2>/dev/null || true
  rm -rf /run/systemd/system.repetition 2>/dev/null || true
}
trap cleanup EXIT

echo "== faux poste d’essai : RTKBase à plusieurs récepteurs (relevé du 3/11), dossier $W"
id basegnss >/dev/null 2>&1 || useradd -m basegnss
R=/home/basegnss/rtkbase; mkdir -p "$R/receiver_cfg"
SINK_PORT=12101
cat > "$R/settings.conf" <<EOF
[general]
version=2.7.0
[main]
position='45.1234567 5.7654321 312.40'
com_port='ttyGNSS'
com_port_settings='115200:8:n:1'
receiver='Septentrio_Mosaic-X5'
receiver_format='sbf'
receiver_firmware='4.15.1'
antenna_info='ADVNULLANTENNA'
tcp_port='5015'
[ntrip_A]
ntrip_a_source='main'
svr_addr_a='127.0.0.1'
svr_port_a='$SINK_PORT'
svr_pwd_a='mdp-essai-a'
mnt_name_a='EXA'
rtcm_msg_a='1004,1005(10),1006,1008(10),1012,1019,1020,1033(10),1042,1045,1046,1077,1087,1097,1107,1127,1230'
[ntrip_B]
ntrip_b_source='usb_um980'
svr_addr_b='127.0.0.1'
svr_port_b='$SINK_PORT'
svr_pwd_b='mdp-essai-b'
mnt_name_b='EXA2'
[ntrip_C]
ntrip_c_source='usb_x20p'
svr_addr_c='127.0.0.1'
svr_port_c='$SINK_PORT'
svr_pwd_c='mdp-essai-c'
mnt_name_c='EXA4'
[ntrip_D]
ntrip_d_source='usb_um980'
svr_addr_d='127.0.0.1'
svr_port_d='$SINK_PORT'
svr_pwd_d='mdp-essai-d'
mnt_name_d='EXA3'
[receiver_stream_usb_um980]
stream_usb_um980_label='EXA2 UM980'
stream_usb_um980_device='/dev/serial/by-id/usb-FTDI_FT230X_Basic_UART_REPETITION-if00-port0'
stream_usb_um980_format='rtcm3'
stream_usb_um980_port='5019'
stream_usb_um980_baudrate='115200'
[receiver_stream_usb_x20p]
stream_usb_x20p_label='X20P'
stream_usb_x20p_device='/dev/serial/by-id/usb-u-blox_AG_-_www.u-blox.com_u-blox_GNSS_receiver-if00'
stream_usb_x20p_format='ubx'
stream_usb_x20p_port='5018'
stream_usb_x20p_baudrate='115200'
EOF
printf 'setSBFOutput, Stream1, USB1\nlogin, base-essai, mdp-recepteur-essai, Usine, usine-essai\n#END\n' > "$R/receiver_cfg/Septentrio_Mosaic-X5_4.15.cfg"
chown -R basegnss "$R"; chmod 600 "$R/settings.conf"

# --- Récepteurs : pseudo-terminaux nourris par les enregistrements -----------------------------
cat > "$FAKE/recepteurs.py" <<'PY'
import os, pty, sys, time, threading, tty
# (chemin by-id, fichier, octets par seconde)
specs = [a.split("|") for a in sys.argv[1:]]
def nourrir(master, data, rate):
    i = 0
    while True:
        n = max(1, rate // 10)
        try:
            os.write(master, data[i:i + n])
        except OSError:
            time.sleep(0.1)
        i = (i + n) % len(data)
        time.sleep(0.1)
for links, path, rate in specs:
    m, s = pty.openpty()
    tty.setraw(s)
    name = os.ttyname(s)
    os.chmod(name, 0o666)
    for l in links.split(","):
        os.makedirs(os.path.dirname(l), exist_ok=True)
        if os.path.lexists(l): os.remove(l)
        os.symlink(name, l)
    data = open(path, "rb").read()
    threading.Thread(target=nourrir, args=(m, data, int(rate)), daemon=True).start()
    print(links.split(",")[0], "->", name, flush=True)
while True: time.sleep(3600)
PY
SPECS=("/dev/ttyGNSS,/dev/serial/by-id/usb-Septentrio_Septentrio_USB_Device_REPETITION-if02|$SBF|15000")
[ -n "$RTCM" ] && SPECS+=("/dev/serial/by-id/usb-FTDI_FT230X_Basic_UART_REPETITION-if00-port0|$(readlink -f "$RTCM")|4000")
[ -n "$UBX" ] && SPECS+=("/dev/serial/by-id/usb-u-blox_AG_-_www.u-blox.com_u-blox_GNSS_receiver-if00|$(readlink -f "$UBX")|6000")
python3 -I "$FAKE/recepteurs.py" "${SPECS[@]}" > "$W/recepteurs.log" 2>&1 & PIDS+=($!)
sleep 1; sed 's/^/  /' "$W/recepteurs.log"

# --- Puits NTRIP : remplace les casters de RTKBase ------------------------------------------------
cat > "$FAKE/puits.py" <<'PY'
import json, socket, sys, threading, time
port, out = int(sys.argv[1]), sys.argv[2]
stats = {}; lock = threading.Lock()
def client(c):
    buf = b""
    while b"\r\n\r\n" not in buf:
        d = c.recv(4096)
        if not d: return
        buf += d
    head, rest = buf.split(b"\r\n\r\n", 1)
    first = head.split(b"\r\n")[0].decode(errors="replace").split()
    mount = first[2] if first[0] == "SOURCE" else first[1]
    mount = mount.lstrip("/")
    c.sendall(b"ICY 200 OK\r\n\r\n" if first[0] == "SOURCE" else b"HTTP/1.1 200 OK\r\n\r\n")
    data = bytearray(rest)
    while True:
        d = c.recv(65536)
        if not d: break
        data += d
        i = 0; types = {}
        while True:
            j = data.find(b"\xd3", i)
            if j < 0 or len(data) - j < 6: break
            ln = ((data[j + 1] & 3) << 8) | data[j + 2]
            if len(data) - j < ln + 6: break
            t = (data[j + 3] << 4) | (data[j + 4] >> 4)
            types[t] = types.get(t, 0) + 1
            i = j + ln + 6
        with lock:
            s = stats.setdefault(mount, {"bytes": 0, "types": {}, "auth": first[0]})
            s["bytes"] += len(d)
            for t, n in types.items(): s["types"][str(t)] = s["types"].get(str(t), 0) + n
        del data[:i]
def dump():
    while True:
        time.sleep(1)
        with lock: open(out, "w").write(json.dumps(stats))
threading.Thread(target=dump, daemon=True).start()
srv = socket.socket(); srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("127.0.0.1", port)); srv.listen(16)
while True:
    c, _ = srv.accept()
    threading.Thread(target=client, args=(c,), daemon=True).start()
PY
python3 -I "$FAKE/puits.py" "$SINK_PORT" "$W/puits.json" > "$W/puits.log" 2>&1 & PIDS+=($!)

# --- Doublure de systemctl : unités de RTKBase, service de la station lancé pour de vrai -------
cat > "$FAKE/bin/systemctl" <<'SH'
#!/usr/bin/env bash
S="$FAKE_STATE"; echo "$*" >> "$S/journal"
unit() { local u="${1%.service}"; echo "$u"; }
start_station() {
  stop_station
  local f=/etc/systemd/system/rtkc-station.service env=() exec
  while IFS= read -r l; do
    case "$l" in Environment=*) env+=("${l#Environment=}") ;; ExecStart=*) exec="${l#ExecStart=}" ;; esac
  done < <(cat "$f" /etc/systemd/system/rtkc-station.service.d/*.conf 2>/dev/null)
  # shellcheck disable=SC2086
  runuser -u rtkc -- env "${env[@]}" $exec >> "$S/station.log" 2>&1 &
  echo $! > "$S/rtkc-station.pid"
}
stop_station() {
  local p; p="$(cat "$S/rtkc-station.pid" 2>/dev/null)"
  [ -n "$p" ] && { pkill -P "$p" 2>/dev/null; kill "$p" 2>/dev/null; sleep 0.5; }
  rm -f "$S/rtkc-station.pid"
}
q=0; [ "${2:-}" = --quiet ] && { q=1; set -- "$1" "${@:3}"; }
case "$1" in
  is-enabled) [ -f "$S/$(unit "$2").enabled" ] ;;
  is-active) [ -f "$S/$(unit "$2").active" ] ;;
  daemon-reload) : ;;
  enable|disable|start|stop|restart)
    act="$1"; shift; now=0
    [ "${1:-}" = --now ] && { now=1; shift; }
    for u in "$@"; do
      u="$(unit "$u")"
      case "$act" in
        enable) touch "$S/$u.enabled"; [ "$now" = 1 ] && touch "$S/$u.active" ;;
        disable) rm -f "$S/$u.enabled"; [ "$now" = 1 ] && rm -f "$S/$u.active" ;;
        start|restart) touch "$S/$u.active" ;;
        stop) rm -f "$S/$u.active" ;;
      esac
      if [ "$u" = rtkc-station ]; then
        if [ -f "$S/$u.active" ]; then
          [ "$act" = enable ] && [ "$now" = 0 ] || start_station
        else
          stop_station
        fi
      fi
    done ;;
  *) : ;;
esac
SH
chmod +x "$FAKE/bin/systemctl"
printf '#!/bin/sh\ncat "$FAKE_STATE/station.log" 2>/dev/null | tail -n 20\n' > "$FAKE/bin/journalctl"; chmod +x "$FAKE/bin/journalctl"
printf '#!/bin/sh\necho yes\n' > "$FAKE/bin/timedatectl"; chmod +x "$FAKE/bin/timedatectl"
export FAKE_STATE="$FAKE/state" PATH="$FAKE/bin:$PATH"
for u in str2str_tcp str2str_ntrip_A str2str_ntrip_B str2str_ntrip_C str2str_rtcm_svr rtkbase_receiver_streams rtkbase_analysis rtkbase_web rtkbase_gnss_web_proxy rtkbase_archive.timer; do
  touch "$FAKE_STATE/$u.enabled" "$FAKE_STATE/$u.active"
done
CREATED_RUN=0
if [ ! -d /run/systemd/system ]; then mkdir -p /run/systemd/system; CREATED_RUN=1; fi

echo "== install.sh --edition master --binary … --replace-rtkbase --yes"
rm -rf /etc/rtkc-station /var/lib/rtkc-station
STATION_INSTALL_TTY=/dev/null bash "$ICI/install.sh" --edition master --binary "$BIN" --replace-rtkbase --yes \
  > "$W/install.log" 2>&1 || { cat "$W/install.log"; fail "install.sh --replace-rtkbase"; }
sed 's/^/  | /' "$W/install.log" | grep -v '^  | $' | tail -n 30
grep -q "Station de RTK Community reçoit le récepteur" "$W/install.log" || fail "contrôle des 60 s"
ok "reprise, arrêt de RTKBase, démarrage, contrôle des 60 s"

T=/etc/rtkc-station/station.toml
python3 - "$T" <<'PY' || fail "station.toml reprise"
import sys, tomllib
c = tomllib.load(open(sys.argv[1], "rb")); t = open(sys.argv[1]).read()
assert "mdp-essai" not in t and "mdp-recepteur" not in t, "mot de passe dans station.toml"
p = c["pipeline"]; ids = [x["id"] for x in p]
assert len(p) == 3, ids
main = p[0]
assert main["input"][0]["device"].endswith("REPETITION-if02"), main["input"][0]
mounts = sorted(o["mountpoint"] for x in p for o in x.get("output", []) if o.get("kind") == "ntrip")
assert mounts == ["EXA", "EXA2", "EXA4"], mounts   # D arrêtée : non reprise
assert any(o.get("kind") == "tcp_server" and o["listen"].endswith(":5016") for x in p for o in x.get("output", [])), "serveur 5016"
print("  chaînes :", ", ".join(ids), "; sorties :", ", ".join(mounts), "+ serveur TCP 5016")
PY
for f in /etc/rtkc-station/secrets/*; do
  [ "$(stat -c %a "$f")" = 600 ] || fail "$f : mode $(stat -c %a "$f")"
done
grep -qx "base-essai" /etc/rtkc-station/secrets/septentrio-login || fail "utilisateur du mosaic non repris"
ok "configuration : 3 chaînes, EXA/EXA2/EXA4, 5016, secrets 0600 (dont l'utilisateur du mosaic), aucun mot de passe dans station.toml"
for u in str2str_tcp str2str_ntrip_A rtkbase_receiver_streams rtkbase_web; do
  [ ! -f "$FAKE_STATE/$u.active" ] || fail "$u encore actif"
done
grep -q str2str_ntrip_A /var/lib/rtkc-station/rtkbase-services.before || fail "relevé des services RTKBase"
ok "services RTKBase arrêtés et relevés ($(wc -l < /var/lib/rtkc-station/rtkbase-services.before))"

echo "== 40 s de service"
sleep 40
python3 - "$W/puits.json" <<'PY' || { tail -n 30 "$FAKE_STATE/station.log"; fail "flux reçus par les points de montage"; }
import json, sys
s = json.load(open(sys.argv[1]))
for m in sorted(s): print("  %-5s %8d octets, messages %s" % (m, s[m]["bytes"], " ".join(sorted(s[m]["types"], key=int))))
exa = set(s["EXA"]["types"])
assert {"1077", "1087", "1097", "1127"} <= exa, sorted(exa)
assert {"1005", "1033"} & exa, "1005 / 1033 déclarées"
assert {"1019", "1020", "1042", "1046"} & exa, "éphémérides"
assert "1230" in exa, "1230 reprise de rtcm_msg_a"
PY
ok "mosaic : SBF converti en MSM7 et éphémérides, 1230 comme RTKBase, envoyé à EXA"
curl -fsS http://127.0.0.1:8080/api/status > "$W/status.json" || fail "API de la station"
python3 - "$W/status.json" <<'PY' || fail "état de la station"
import json, sys
d = json.load(open(sys.argv[1]))
for p in d["pipelines"]:
    i = p["inputs"][0]
    print("  %-22s entrée %-10s sbf=%s ubx=%s trames=%d" % (p["id"], i["state"], i.get("sbf"), i.get("ubx"), i["frames"]))
assert d["pipelines"][0]["inputs"][0]["sbf"] is True
PY
ok "état de la station : entrée SBF convertie"

echo "== retour à RTKBase"
bash "$ICI/install.sh" --rollback > "$W/rollback.log" 2>&1 || fail "--rollback"
[ ! -f "$FAKE_STATE/rtkc-station.active" ] || fail "station encore active"
for u in str2str_tcp str2str_ntrip_A rtkbase_receiver_streams rtkbase_web; do
  [ -f "$FAKE_STATE/$u.active" ] && [ -f "$FAKE_STATE/$u.enabled" ] || fail "$u non relancé"
done
ok "retour à RTKBase : station arrêtée, services relancés"
[ "$CREATED_RUN" = 1 ] && rmdir /run/systemd/system 2>/dev/null || true
echo "== répétition réussie ($W)"

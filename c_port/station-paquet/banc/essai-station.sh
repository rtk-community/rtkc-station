#!/usr/bin/env bash
# Banc d'installation de la Station C : configuration du même genre que celle du poste d’essai (quatre
# chaînes, mosaic-X5 en SBF, X20P en UBX, deux UM980 en RTCM 3, EXA/EXA2/EXA4 vers un caster
# en NTRIP 1, serveur TCP, RINEX), tout sur 127.0.0.1, ports 25200-25299.
#
#   essai-station.sh prepare <dossier>               configuration, secrets factices
#   essai-station.sh pairs <dossier> <faux_recepteur> faux récepteurs (25201-25204) et faux caster (25210)
#   essai-station.sh verifie <dossier> [port_api]     contrôle : chaînes, sorties, caster, 25216, RINEX
#
# Le programme essayé se lance à part (directement ou par le service d'essai), avec
# STATION_CONFIG=<dossier>/etc/station.toml. Aucune connexion hors de 127.0.0.1.
set -euo pipefail
ICI="$(cd "$(dirname "$0")" && pwd)"
cmd="${1:?prepare|pairs|verifie}"; D="${2:?dossier}"

case "$cmd" in
prepare)
  mkdir -p "$D/etc/secrets" "$D/var" "$D/log"
  chmod 0700 "$D/etc/secrets"
  for f in ntrip_a ntrip_b ntrip_c ntrip_d; do
    # Mot de passe factice du banc (jamais un vrai secret).
    printf 'essai-%s\n' "$f" > "$D/etc/secrets/$f"; chmod 0600 "$D/etc/secrets/$f"
  done
  cat > "$D/etc/station.toml" <<EOF
# Banc : forme du station.toml du poste d’essai (crates/station-core/tests/fixtures/station-master-quatre.toml),
# récepteurs et caster remplacés par des faux sur 127.0.0.1.
version = 1

[station]
name = "EXA"

[api]
listen = "127.0.0.1:${API_PORT:-25280}"

[[pipeline]]
id = "septentrio-mosaic-x5"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:25201"

[pipeline.station]
station_id = 0
llh = [45.123456700, 5.765432100, 312.4000]
antenna = "ADVNULLANTENNA"
receiver = "Septentrio_Mosaic-X5"
firmware = "4.15.1"
antenna_group = "EXA"

[[pipeline.output]]
kind = "ntrip"
name = "A caster.example.org (faux)"
host = "127.0.0.1"
port = 25210
mountpoint = "EXA"
version = 1
password_file = "secrets/ntrip_a"

[[pipeline.output]]
kind = "tcp_server"
listen = "127.0.0.1:25216"

[[pipeline.output]]
kind = "rinex"
dir = "$D/var/enregistrements/septentrio-mosaic-x5"
version = "3.05"
period = "hourly"
interval_s = 1.0
keep_days = 30
gzip = true
hatanaka = true
marker = "EXA000FRA"

[[pipeline.output]]
kind = "file"
dir = "$D/var/rtcm/septentrio-mosaic-x5"
keep_days = 7

[[pipeline]]
id = "um980"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:25202"

[pipeline.station]
station_id = 0
llh = [45.123456700, 5.765432100, 312.4000]
antenna = "ADVNULLANTENNA"
receiver = "UM980"
antenna_group = "EXA"

[[pipeline.output]]
kind = "ntrip"
enabled = false
name = "D caster.example.org (faux)"
host = "127.0.0.1"
port = 25210
mountpoint = "EXA3"
version = 1
password_file = "secrets/ntrip_d"

[[pipeline]]
id = "exa3-um980"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:25203"

[pipeline.station]
station_id = 0
llh = [45.123456700, 5.765432100, 312.4000]
antenna = "ADVNULLANTENNA"
receiver = "EXA3 UM980"
antenna_group = "EXA"

[[pipeline.output]]
kind = "ntrip"
name = "B caster.example.org (faux)"
host = "127.0.0.1"
port = 25210
mountpoint = "EXA2"
version = 1
password_file = "secrets/ntrip_b"

[[pipeline.output]]
kind = "rinex"
dir = "$D/var/enregistrements/exa3-um980"
version = "3.05"
period = "daily"
interval_s = 1.0
keep_days = 30
gzip = true
hatanaka = true
marker = "EXA200FRA"

[[pipeline]]
id = "x20p"

[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:25204"

[pipeline.station]
station_id = 0
llh = [45.123456700, 5.765432100, 312.4000]
antenna = "ADVNULLANTENNA"
receiver = "X20P"
antenna_group = "EXA"

[[pipeline.output]]
kind = "ntrip"
name = "C caster.example.org (faux)"
host = "127.0.0.1"
port = 25210
mountpoint = "EXA4"
version = 1
password_file = "secrets/ntrip_c"
EOF
  chmod 0600 "$D/etc/station.toml"
  echo "configuration : $D/etc/station.toml"
  ;;
pairs)
  FR="${3:?faux_recepteur}"
  : > "$D/pids"
  i=0
  for m in sbf rtcm rtcm ubx; do
    i=$((i + 1))
    "$FR" "$m" "$((40 + i))" "$((25200 + i))" 2>>"$D/log/faux-recepteurs.log" &
    echo $! >> "$D/pids"
  done
  python3 -I "$ICI/faux_caster.py" 25210 "$D/caster.json" 2>>"$D/log/faux-caster.log" &
  echo $! >> "$D/pids"
  echo "pairs lancés (PID dans $D/pids)"
  ;;
verifie)
  PORT="${3:-${API_PORT:-25280}}"
  python3 -I - "$D" "$PORT" <<'EOF'
import json, os, socket, sys, time, urllib.request
d, port = sys.argv[1], int(sys.argv[2])
ok = True
def faux(msg):
    global ok
    ok = False
    print('ÉCHEC :', msg)
s = json.load(urllib.request.urlopen(f'http://127.0.0.1:{port}/api/status', timeout=5))
print('programme :', s.get('version'), '| édition', s.get('edition'), '| santé', s.get('health'))
attendu = {'septentrio-mosaic-x5': ('SBF', 'EXA'), 'um980': ('-', None), 'exa3-um980': ('-', 'EXA2'), 'x20p': ('UBX', 'EXA4')}
vus = {}
for p in s.get('pipelines', []):
    vus[p['id']] = p
    for i in p.get('inputs', []):
        brut = 'SBF' if i.get('sbf') else 'UBX' if i.get('ubx') else '-'
        print(f"chaîne {p['id']:22} entrée {i.get('state'):10} trames {i.get('frames')} brut {brut}")
        if i.get('state') != 'receiving':
            faux(f"{p['id']} : entrée {i.get('state')}")
        if p['id'] in attendu and brut != attendu[p['id']][0]:
            faux(f"{p['id']} : brut {brut}, attendu {attendu[p['id']][0]}")
    for o in p.get('outputs', []):
        print(f"      sortie {o.get('label')!s:28} {o.get('state')!s:10} octets {o.get('bytes')} erreur {o.get('last_error')}")
for k in attendu:
    if k not in vus:
        faux(f'chaîne {k} absente')
c = json.load(open(os.path.join(d, 'caster.json')))
for m in ('EXA', 'EXA2', 'EXA4'):
    p = c.get(m)
    if not p:
        faux(f'{m} : aucune source au caster')
        continue
    msm = sum(v for t, v in p['types'].items() if 1071 <= int(t) <= 1137)
    eph = sum(v for t, v in p['types'].items() if t in ('1019', '1020', '1042', '1045', '1046'))
    sta = sum(v for t, v in p['types'].items() if t in ('1005', '1006'))
    age = time.time() * 1000 - p['derniere_ms']
    print(f"caster {m:5} connexions {p['connexions']} octets {p['octets']} trames {p['trames']} (MSM {msm}, éph {eph}, 1005/6 {sta}) crc faux {p['crc_faux']} dernier envoi il y a {age/1000:.1f} s")
    if msm == 0 or eph == 0 or sta == 0 or p['crc_faux'] or age > 5000:
        faux(f'{m} : flux incomplet')
if 'EXA3' in c:
    faux('EXA3 (sortie suspendue) a reçu une source')
t = socket.create_connection(('127.0.0.1', 25216), timeout=5)
t.settimeout(3)
n = 0
fin = time.time() + 3
while time.time() < fin:
    try:
        x = t.recv(65536)
    except socket.timeout:
        break
    if not x:
        break
    n += len(x)
print('serveur TCP 25216 :', n, 'octets en 3 s')
if n == 0:
    faux('serveur TCP muet')
for ch in ('septentrio-mosaic-x5', 'exa3-um980'):
    r = os.path.join(d, 'var/enregistrements', ch)
    f = [os.path.join(a, x) for a, _, xs in os.walk(r) for x in xs]
    print('RINEX', ch, ':', len(f), 'fichiers ;', ', '.join(sorted(os.path.relpath(x, r) + f' ({os.path.getsize(x)} o)' for x in f)))
    if not f:
        faux(f'RINEX {ch} : aucun fichier')
print('RÉSULTAT :', 'tout est bon' if ok else 'ÉCHEC')
sys.exit(0 if ok else 1)
EOF
  ;;
*) echo "commande inconnue : $cmd" >&2; exit 2 ;;
esac

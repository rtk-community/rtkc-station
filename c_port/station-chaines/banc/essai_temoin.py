# SPDX-License-Identifier: AGPL-3.0-or-later
"""Le programme témoin, lancé comme sur le banc : bilan, démarrage sans heure, arrêt sur une heure fausse."""
import json
import math
import subprocess
import sys


def gga(corps):
    somme = 0
    for c in corps.encode():
        somme ^= c
    return f"${corps}*{somme:02X}\r\n"


def fix(heure, est="00000.00000", nord="0000.00000"):
    return gga(f"GNGGA,{heure},{nord},N,{est},E,4,12,1,7,M,4,M,1.5,")


def lancer(lignes):
    return subprocess.run([sys.argv[1]], input=("0,0,10\n" + "".join(lignes)).encode(),
                          capture_output=True, timeout=30)


sans_heure = [gga("GNGGA,,,,,,0,00,99.99,,,,,,")] * 30
r = lancer(sans_heure + [fix("000001"), fix("000002", est="00000.00060"), fix("000004", nord="0000.00060")])
assert r.returncode == 0, r.stderr.decode()
b = json.loads(r.stdout)
assert (b["span_s"], b["observed"], b["missing_s"], b["fixed"], b["rejected"]) == (4, 3, 1, 3, 30), b
# 0,0006 minute d'arc à l'équateur : 1,113 m vers l'est, 1,106 m vers le nord.
assert 1.11 < b["horizontal_max_m"] < 1.12, b
assert abs(b["horizontal_rms_m"] - math.sqrt((1.11319 ** 2 + 1.10574 ** 2) / 3)) < 1e-3, b
assert abs(b["vertical_rms_m"] - 1) < 1e-3 and b["age_max_s"] == 1.5, b

# Le saut d'une heure affiche un bilan horaire, puis les rejets arrêtent le banc sans bilan final.
r = lancer([fix("000001"), fix("010000")] + [fix(f"00000{i}") for i in range(2, 7)])
assert r.returncode == 1 and r.stdout.count(b"\n") == 1 and "5 relevés" in r.stderr.decode(), (r.returncode, r.stderr)
print("Témoin RTK : bilan, démarrage sans heure et arrêt sur heure fausse, 0 écart")

#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 RTK Community
"""Envoi au hub de la position calculée (contrat 24), face à un faux hub sur 127.0.0.1.

Usage : python3 -I station-position/banc/envoi.py <envoi-essai>"""
import http.server
import json
import os
import subprocess
import sys
import tempfile
import threading

T0 = 1798700000000
MIN, H = 60000, 3600000
CONTROLE = "/api/v1/station/position-check"
DECLARER = "/api/v1/station/reference-change"
ENVOI = "/api/v1/station/computed-position"
CHAMPS = {"mountpoint", "kind", "computation_id", "applied_at_utc", "retained", "point", "ref_frame", "ecef_m", "epoch_year",
          "observed_day", "duration_h", "sigma_enu_m", "products", "verdict", "reasons", "pride", "antenna", "from_broadcast",
          "series", "software_version"}
echecs = []
cas_n = 0


def verifie(ok, quoi):
    if not ok:
        echecs.append(quoi)
        print(f"ÉCHEC : {quoi}", file=sys.stderr)


class Hub(http.server.BaseHTTPRequestHandler):
    recus = []   # (méthode, chemin, en-têtes, corps)
    scenes = {}  # (méthode, chemin) -> réponses à servir avant la normale : (code, corps, en-têtes) ou "coupure"

    def log_message(self, *a):
        pass

    def servir(self, methode):
        n = int(self.headers.get("Content-Length") or 0)
        corps = json.loads(self.rfile.read(n)) if n else None
        Hub.recus.append((methode, self.path, {k.lower(): v for k, v in self.headers.items()}, corps))
        file = Hub.scenes.get((methode, self.path))
        if file:
            r = file.pop(0)
        elif self.path == CONTROLE:
            r = (200, {"api_version": "1.0", "mountpoint": "CT01", "reference": {"source_generation": 2, "generation": 3}}, {})
        elif self.path == DECLARER:
            r = (200, {"applied": False}, {})
        elif methode == "POST":
            r = (201, {"accepted": True, "check": "pending"}, {})
        else:
            ids = [c["computation_id"] for m, p, _, c in Hub.recus if m == "POST" and p == ENVOI]
            r = (200, {"computation_id": ids[-1], "check": "agrees", "reason": None, "neighbours_used": 2,
                       "horizontal_m": 0.006, "up_m": 0.011, "checked_at_utc": "2026-12-28T09:20:00Z"}, {})
        if r == "coupure":
            self.close_connection = True
            self.wfile.flush()
            self.connection.shutdown(2)
            return
        t = json.dumps(r[1]).encode() if r[1] is not None else b""
        self.send_response(r[0])
        for k, v in r[2].items():
            self.send_header(k, v)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(t)))
        self.end_headers()
        self.wfile.write(t)

    def do_GET(self):
        self.servir("GET")

    def do_POST(self):
        self.servir("POST")


def corps(kind="applied", ident="calc-1", **k):
    c = {"kind": kind, "computation_id": ident, "applied_at_utc": "2026-12-28T09:00:00Z" if kind == "applied" else None,
         "retained": True, "point": "arp", "ref_frame": "ETRF2000", "ecef_m": [4231162.779, -332746.923, 4745130.681],
         "epoch_year": 2026.99, "observed_day": "2026-12-26", "duration_h": 24.0, "sigma_enu_m": [0.002, 0.002, 0.005],
         "products": "rapid", "verdict": "ok", "reasons": [],
         "pride": {"status": "agreed", "reason": None, "horizontal_m": 0.003, "up_m": 0.004},
         "antenna": {"igs_type": "TRM57971.00", "radome": "NONE", "arp_height_m": 2.043},
         "from_broadcast": None, "series": None, "software_version": "essai"}
    c.update(k)
    return c


class Station:
    def __init__(self, prog, d, url, jeton="st1.aaaa.bbbb"):
        self.a = os.environ.get("ENVOI_LANCEUR", "").split() + [prog, d, url, jeton]
        self.lancer()

    def lancer(self):
        self.p = subprocess.Popen(self.a, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

    def dire(self, ligne):
        self.p.stdin.write(ligne + "\n")
        self.p.stdin.flush()
        return self.p.stdout.readline().strip()

    def deposer(self, c):
        return self.dire("deposer " + json.dumps(c))

    def a_l_heure(self, ms):
        self.dire(f"heure {ms}")
        self.dire("tic")

    def vue(self):
        return json.loads(self.dire("vue"))

    def fermer(self):
        self.p.stdin.close()
        verifie(self.p.wait(30) == 0, f"le programme d'essai sort en erreur : {self.p.returncode}")


def recus(methode=None, chemin=None):
    return [r for r in Hub.recus if (not methode or r[0] == methode) and (not chemin or r[1] == chemin)]


def cas(prog, url, scenes=None, jeton="st1.aaaa.bbbb"):
    global cas_n
    cas_n += 1
    Hub.recus, Hub.scenes = [], {k: list(v) for k, v in (scenes or {}).items()}
    d = tempfile.mkdtemp(prefix="envoi-")
    return Station(prog, d, url, jeton)


def main():
    prog = os.path.abspath(sys.argv[1])
    hub = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Hub)
    threading.Thread(target=hub.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{hub.server_port}"

    # Le chemin entier : contrôle de position, déclaration, envoi, puis relecture du contrôle 10 minutes après.
    s = cas(prog, url)
    verifie(s.deposer(corps()) == "oui", "dépôt accepté")
    verifie(not Hub.recus, "rien avant le premier tour")
    s.dire("tic")
    verifie([(m, p) for m, p, _, _ in Hub.recus] == [("GET", CONTROLE), ("POST", DECLARER), ("POST", ENVOI)], f"ordre : {Hub.recus}")
    _, _, h, d = recus("POST", DECLARER)[0]
    verifie(d["reason"] == "new_survey" and d["mountpoint"] == "CT01" and d["effective_at_utc"] == "2026-12-28T09:00:00Z"
            and h["if-match"] == '"2"' and len(h["idempotency-key"]) == 36, f"déclaration : {d} {h}")
    _, _, h2, c = recus("POST", ENVOI)[0]
    verifie(set(c) == CHAMPS and c["mountpoint"] == "CT01" and c["kind"] == "applied", f"champs du contrat : {sorted(set(c) ^ CHAMPS)}")
    verifie(h2["idempotency-key"] != h["idempotency-key"] and h2["authorization"] == "Bearer st1.aaaa.bbbb", "clés distinctes et jeton")
    verifie(s.vue()["applique"]["etat"] == "envoye" and s.vue()["controle"] is None, f"envoyé : {s.vue()}")
    s.a_l_heure(T0 + 9 * MIN)
    verifie(not recus("GET", ENVOI), "relecture pas avant 10 minutes")
    s.a_l_heure(T0 + 11 * MIN)
    verifie(len(recus("GET", ENVOI)) == 1 and s.vue()["controle"]["check"] == "agrees", f"contrôle lu : {s.vue()}")
    s.a_l_heure(T0 + 48 * H)
    verifie(len(Hub.recus) == 4, f"fini : plus aucune requête ({len(Hub.recus)})")
    s.fermer()

    # Coupure après l'envoi, puis redémarrage : même clé, même contenu.
    s = cas(prog, url, {("POST", ENVOI): ["coupure"]})
    s.deposer(corps())
    s.dire("tic")
    verifie(s.vue()["applique"] == {"etat": "attente", "code": "network", "id": "calc-1"} or s.vue()["applique"]["etat"] == "attente",
            f"coupure : en attente : {s.vue()}")
    s.fermer()
    s.lancer()
    s.a_l_heure(T0 + 2 * MIN)
    a, b = recus("POST", ENVOI)[:2] if len(recus("POST", ENVOI)) > 1 else (None, None)
    verifie(a and a[2]["idempotency-key"] == b[2]["idempotency-key"] and a[3] == b[3], "rejeu avec la même clé et le même contenu")
    verifie(len(recus("POST", DECLARER)) == 1, "la déclaration acceptée n'est pas refaite")
    s.fermer()

    # 429 : attendre ce que le hub demande, puis 201.
    s = cas(prog, url, {("POST", ENVOI): [(429, {"code": "rate_limited", "retry_after_s": 7200}, {})]})
    s.deposer(corps("monitoring", series={"days": 1, "state": "not_enough"}))
    s.dire("tic")
    s.a_l_heure(T0 + 119 * MIN)
    verifie(len(recus("POST", ENVOI)) == 1, "429 : pas avant le délai demandé")
    s.a_l_heure(T0 + 121 * MIN)
    verifie(len(recus("POST", ENVOI)) == 2 and s.vue()["suivi"]["etat"] == "envoye", f"429 puis 201 : {s.vue()}")
    verifie(not recus("POST", DECLARER) and not recus("GET", ENVOI), "surveillance : ni déclaration ni relecture")
    s.fermer()

    # 503 : délai croissant.
    s = cas(prog, url, {("POST", ENVOI): [(503, {"code": "unavailable"}, {})] * 2})
    s.deposer(corps("monitoring"))
    s.dire("tic")
    s.a_l_heure(T0 + 59000)
    verifie(len(recus("POST", ENVOI)) == 1, "503 : pas avant une minute")
    s.a_l_heure(T0 + 61000)
    s.a_l_heure(T0 + 61000 + 4 * MIN)
    verifie(len(recus("POST", ENVOI)) == 2, "503 deux fois : cinq minutes ensuite")
    s.a_l_heure(T0 + 61000 + 6 * MIN)
    verifie(len(recus("POST", ENVOI)) == 3 and s.vue()["suivi"]["etat"] == "envoye", "503 puis 201")
    s.fermer()

    # Hub d'avant : 404 sans code base_unknown, ou 405. Un essai par jour.
    for code, rep in ((404, (404, {"code": "not_found"}, {})), (405, (405, None, {}))):
        s = cas(prog, url, {("POST", ENVOI): [rep] * 3})
        s.deposer(corps("monitoring"))
        s.dire("tic")
        s.a_l_heure(T0 + 23 * H)
        v = s.vue()
        verifie(len(recus("POST", ENVOI)) == 1 and v["hub_ancien"] is True and v["suivi"]["code"] == "hub_ancien",
                f"ancien hub {code} : {v} {len(recus('POST', ENVOI))}")
        s.a_l_heure(T0 + 25 * H)
        verifie(len(recus("POST", ENVOI)) == 2, f"ancien hub {code} : nouvel essai le lendemain")
        s.fermer()

    # Refus définitifs : base inconnue, champ refusé, conflit de clé.
    for code, motif in ((404, "base_unknown"), (422, "invalid_value"), (409, "idempotency_conflict"), (422, "idempotency_key_reused")):
        s = cas(prog, url, {("POST", ENVOI): [(code, {"code": motif}, {})]})
        s.deposer(corps("monitoring"))
        s.dire("tic")
        s.a_l_heure(T0 + 72 * H)
        v = s.vue()
        verifie(len(recus("POST", ENVOI)) == 1 and v["suivi"] == {"etat": "refuse", "code": motif, "id": "calc-1"} and not v["hub_ancien"],
                f"refus {code} {motif} : {v}")
        s.fermer()

    # Génération changée pendant la déclaration : on relit et on déclare avec une autre clé.
    s = cas(prog, url, {("POST", DECLARER): [(412, {"code": "generation_conflict"}, {})]})
    s.deposer(corps())
    s.dire("tic")
    s.a_l_heure(T0 + 2 * MIN)
    d = recus("POST", DECLARER)
    verifie(len(d) == 2 and d[0][2]["idempotency-key"] != d[1][2]["idempotency-key"] and len(recus("POST", ENVOI)) == 1, "412 : redéclaré")
    s.fermer()

    # Pas appairée : aucune requête, la demande reste.
    s = cas(prog, url, jeton="-")
    s.deposer(corps())
    s.dire("tic")
    s.a_l_heure(T0 + 24 * H)
    verifie(not Hub.recus and s.vue()["applique"]["etat"] == "attente", f"sans appairage : {Hub.recus}")
    s.a_l_heure(T0 + 31 * 24 * H)
    verifie(s.vue()["applique"]["etat"] == "abandonne", "abandon après 30 jours")
    s.fermer()

    # PRIDE en désaccord ou résultat non retenu : jamais d'« applied ». La surveillance, elle, le dit sans coordonnées.
    s = cas(prog, url)
    verifie(s.deposer(corps(pride={"status": "disagreed", "reason": None, "horizontal_m": 0.06, "up_m": 0.1})) == "non", "désaccord refusé")
    verifie(s.deposer(corps(retained=False, ecef_m=None, sigma_enu_m=None)) == "non", "non retenu refusé")
    verifie(s.deposer(corps("autre")) == "non", "type inconnu refusé")
    s.dire("tic")
    verifie(not Hub.recus, "aucune requête")
    s.fermer()

    # Un dépôt plus récent remplace celui qui attendait.
    s = cas(prog, url, {("POST", ENVOI): [(503, {"code": "unavailable"}, {})]})
    s.deposer(corps("monitoring", "jour-1"))
    s.dire("tic")
    s.deposer(corps("monitoring", "jour-2"))
    s.dire("tic")
    e = recus("POST", ENVOI)
    verifie(len(e) == 2 and e[1][3]["computation_id"] == "jour-2" and e[0][2]["idempotency-key"] != e[1][2]["idempotency-key"],
            "la journée suivante remplace")
    s.fermer()

    hub.shutdown()
    if echecs:
        sys.exit(f"envoi au hub : {len(echecs)} échec(s)")
    print(f"envoi au hub : {cas_n} cas, 0 échec")


if __name__ == "__main__":
    main()

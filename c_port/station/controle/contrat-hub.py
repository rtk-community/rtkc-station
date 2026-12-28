# SPDX-License-Identifier: AGPL-3.0-or-later
"""Une Station reliée à un hub simulé : message de l'opérateur, puis correction dont le repère est à vérifier.
Tout sur 127.0.0.1. Lancer par test-contrat-hub (réseau isolé)."""
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import shlex
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time

LLH = [45.123456700, 5.765432100, 312.4]
DELTA = [0.4, -0.5, 0.02]


def heure():
    return time.strftime("%Y-%m-%dT%H:%M:%S.000Z", time.gmtime())


class Hub(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self):
        super().__init__(("127.0.0.1", 0), Reponse)
        self.repere, self.declarations, self.avis, self.message = None, 0, [], heure()
        threading.Thread(target=self.serve_forever, daemon=True).start()


class Reponse(BaseHTTPRequestHandler):
    def rendre(self, code, corps):
        b = json.dumps({"api_version": "1.0", "mountpoint": "CT01", "hub_instance_id": "hub-essai", "time_scale": "UTC",
                        "observed_at_utc": heure(), **corps}).encode()
        self.send_response(code)
        self.send_header("content-type", "application/json")
        self.send_header("content-length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def do_GET(self):
        h, (chemin, _, question) = self.server, self.path.partition("?")
        if chemin == "/api/v1/station/events":
            apres = int(dict(x.split("=") for x in question.split("&")).get("after", 0))
            ev = [{"seq": 1, "at_utc": h.message, "type": "operator_message", "severity": "warning",
                   "message": "entretien ce soir", "data": {}}] if apres < 1 else []
            if not ev:
                time.sleep(2)
            self.rendre(200, {"stale_after_s": 120, "oldest_available_seq": 1, "last_seq": 1, "retention_days": 30,
                              "events": ev, "next_after": 1})
        elif chemin == "/api/v1/station/position-check":
            ref = {"source": "auto-ppp", "generation": 3, "reference_generation": 3, "source_generation": 4}
            if h.repere:
                ref["ref_frame"] = h.repere
            self.rendre(200, {"stale_after_s": 600, "reference": ref, "verdict": "stable", "suggested_delta_enu_m": DELTA,
                              "suggested_delta_basis": "hub_reference",
                              "methods": {"network": None, "rtk_links": [], "ppp": None}})
        elif chemin == "/api/v1/station/status":
            self.rendre(200, {"state": "active", "stale_after_s": 30})
        elif chemin in ("/api/v1/meta", "/api/v1/station/generations"):
            self.rendre(200, {"source_generation": 4, "station_features": []})
        else:
            self.rendre(404, {"code": "not_found", "error": "inconnu", "retryable": False})

    def do_POST(self):
        corps = json.loads(self.rfile.read(int(self.headers["content-length"])) or b"{}")
        if self.path == "/avis":
            self.server.avis.append((corps["key"], corps["level"], corps["message"]))
            self.rendre(200, {})
        elif self.path == "/api/v1/station/reference-change":
            self.server.declarations += 1
            self.rendre(202, {"accepted": True, "applied": False, "kind": "reference_change", "declaration_id": 17,
                              "reference_generation": 3})
        else:
            self.rendre(404, {"code": "not_found", "error": "inconnu", "retryable": False})

    def log_message(self, *args):
        pass


def api(route, corps=None):
    h = http.client.HTTPConnection("127.0.0.1", port, timeout=40)
    try:
        h.request("GET" if corps is None else "POST", "/api/" + route, None if corps is None else json.dumps(corps),
                  {"content-type": "application/json", "origin": f"http://127.0.0.1:{port}"})
        r = h.getresponse()
        return r.status, json.loads(r.read())
    finally:
        h.close()


def attendre(condition, delai, quoi):
    fin = time.monotonic() + delai
    while True:
        try:
            if condition():
                return
        except OSError:
            assert p.poll() is None, journal.read_text(errors="replace")[-3000:]
        assert time.monotonic() < fin, (quoi, journal.read_text(errors="replace")[-3000:])
        time.sleep(.3)


def avis_corrige():
    return next((x for x in api("status")[1].get("hub_notices", []) if x["kind"] == "corrected"), None)


programme = Path(sys.argv[1]).resolve()
prefixe = shlex.split(sys.argv[2]) if len(sys.argv) > 2 else []
with tempfile.TemporaryDirectory() as dossier:
    rep = Path(dossier)
    hub = Hub()
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    (rep / "jeton").write_text("st1.essai.local\n")
    (rep / "jeton").chmod(0o600)
    cfg, journal = rep / "station.toml", rep / "journal"
    cfg.write_text(f"""version = 1
[station]
name = "Essai"
[api]
listen = "127.0.0.1:{port}"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:9"
[pipeline.station]
station_id = 0
llh = {LLH}
frame = "RGF93"
[[hub]]
url = "http://127.0.0.1:{hub.server_port}"
token_file = "jeton"
pipeline = "base"
telemetry = false
reports = false
metadata = false
[notify]
webhook = "http://127.0.0.1:{hub.server_port}/avis"
""")
    with journal.open("wb") as sortie:
        p = subprocess.Popen([*prefixe, programme, "-c", cfg], cwd=rep, stdout=sortie, stderr=subprocess.STDOUT,
                             env=dict(PATH=os.environ["PATH"], HOME=dossier, STATION_BASE_DIR=dossier))
    try:
        attendre(lambda: api("status")[0] == 200, 90, "page ouverte")
        attendre(lambda: ("hub.operator", "warning", "entretien ce soir") in hub.avis, 60, "message de l'opérateur non reçu")
        print("Message de l'opérateur : alerte reçue.")

        avant = cfg.read_bytes()
        corps = {"pipeline": "base", "delta_enu_m": DELTA}
        # Hub qui n'indique pas son repère : la page le dit et demande de vérifier.
        attendre(avis_corrige, 60, "correction proposée")
        x = avis_corrige()
        assert x["align"] and x["frame_check"] and x["ref_frame"] == "", x
        code, r = api("correction/apply", corps)
        assert (code, r["code"]) == (409, "frame_unconfirmed"), (code, r)
        # Hub qui l'indique : refus s'il diffère, même confirmé.
        hub.repere = "ITRF2020"
        code, r = api("correction/apply", {**corps, "frame_checked": True})
        assert (code, r["code"]) == (409, "frame_mismatch"), (code, r)
        assert cfg.read_bytes() == avant and not hub.declarations
        print("Repères inconnus ou différents : position inchangée.")
        hub.repere = None
        code, r = api("correction/apply", {**corps, "frame_checked": True})
        assert code == 202 and r["applied"] and hub.declarations == 1, (code, r)
        assert p.wait(60) == 76 and cfg.read_bytes() != avant
        print("Repère vérifié par l'utilisateur : correction appliquée.")
    finally:
        if p.poll() is None:
            p.send_signal(signal.SIGTERM)
            try:
                p.wait(60)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()
        hub.shutdown()
        hub.server_close()

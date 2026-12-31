# SPDX-License-Identifier: AGPL-3.0-or-later
"""Une Station reliée à un hub simulé : messages de l'opérateur selon le niveau choisi, puis corrections dont
le repère est à vérifier.
Tout sur 127.0.0.1. Lancer par test-contrat-hub (réseau isolé)."""
import contextlib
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
PETIT = [0.02, -0.01, 0.03]


def heure():
    return time.strftime("%Y-%m-%dT%H:%M:%S.000Z", time.gmtime())


class Hub(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self):
        super().__init__(("127.0.0.1", 0), Reponse)
        self.releves, self.fonctions, self.statuts, self.conseils = [], None, [], []
        self.repere, self.declarations, self.avis, self.message = None, 0, [], heure()
        self.ecart, self.origine = DELTA, "hub_reference"
        self.messages = [("info", "bonne journée"), ("warning", "entretien ce soir")]
        threading.Thread(target=self.serve_forever, daemon=True).start()


class Reponse(BaseHTTPRequestHandler):
    def rendre(self, code, corps):
        b = json.dumps({"api_version": "1.0", "mountpoint": "CT01", "hub_instance_id": "hub-essai", "time_scale": "UTC",
                        "observed_at_utc": heure(), **corps}).encode()
        self.send_response(code)
        self.send_header("content-type", "application/json")
        self.send_header("content-length", str(len(b)))
        with contextlib.suppress(BrokenPipeError, ConnectionResetError):  # Station arrêtée entre-temps
            self.end_headers()
            self.wfile.write(b)

    def do_GET(self):
        h, (chemin, _, question) = self.server, self.path.partition("?")
        if chemin == "/api/v1/station/events":
            apres = int(dict(x.split("=") for x in question.split("&")).get("after", 0))
            ev = [{"seq": n, "at_utc": h.message, "type": "operator_message", "severity": niveau, "message": texte,
                   "data": {}} for n, (niveau, texte) in enumerate(h.messages, 1) if n == apres + 1]
            if not ev:
                time.sleep(2)
            self.rendre(200, {"stale_after_s": 120, "oldest_available_seq": 1, "last_seq": len(h.messages), "retention_days": 30,
                              "events": ev, "next_after": ev[0]["seq"] if ev else apres})
        elif chemin == "/api/v1/station/position-check":
            ref = {"source": "auto-ppp", "generation": 3, "reference_generation": 3, "source_generation": 4}
            if h.repere:
                ref["ref_frame"] = h.repere
            origine = {"suggested_delta_basis": h.origine} if h.origine else {}
            self.rendre(200, {"stale_after_s": 600, "reference": ref, "verdict": "stable",
                              "suggested_delta_enu_m": h.ecart, **origine,
                              "methods": {"network": None, "rtk_links": [], "ppp": None}})
        elif chemin == "/api/v1/station/status":
            if h.fonctions is None:
                self.rendre(200, {"state": "active", "stale_after_s": 30})
            else:
                h.statuts.append(time.monotonic())
                self.rendre(409, {"code": "no_observation", "error": "aucune fenêtre", "retryable": True,
                                  "retry_after_s": 30})
        elif chemin == "/api/v1/station/stream-advice" and h.fonctions is not None:
            h.conseils.append(time.monotonic())
            self.rendre(409, {"code": "no_observation", "error": "pas encore d’analyse du flux", "retryable": True,
                              "retry_after_s": 120})
        elif chemin == "/api/v1/meta":
            self.rendre(200, {"source_generation": 4, "station_features": h.fonctions or []})
        elif chemin == "/api/v1/station/generations":
            self.rendre(200, {"source_generation": 4, "station_features": []})
        else:
            self.rendre(404, {"code": "not_found", "error": "inconnu", "retryable": False})

    def do_POST(self):
        corps = json.loads(self.rfile.read(int(self.headers["content-length"])) or b"{}")
        if self.path == "/avis":
            self.server.avis.append((corps["key"], corps["level"], corps["message"]))
            self.rendre(200, {})
        elif self.path == "/api/v1/station/telemetry":
            self.server.releves.append(corps)
            self.rendre(202, {"accepted": True, "kind": "telemetry", "sample_id": corps["sample_id"],
                              "next_after_s": 60, "accepted_at_utc": heure()})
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


@contextlib.contextmanager
def station(niveau, telemetrie=False, entree=9, disque=None, **reglages_hub):
    """Une Station et son hub simulé, chacun neuf ; `niveau` : celui des alertes envoyées, None pour celui d'origine."""
    global port, p, journal
    with tempfile.TemporaryDirectory() as dossier:
        rep = Path(dossier)
        hub = Hub()
        vars(hub).update(reglages_hub)
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        (rep / "jeton").write_text("st1.essai.local\n")
        (rep / "jeton").chmod(0o600)
        cfg, journal = rep / "station.toml", rep / "journal"
        sortie_fichier = f'[[pipeline.output]]\nkind = "file"\ndir = "{disque}"\nkeep_days = 90\n' if disque else ""
        cfg.write_text(f"""version = 1
[station]
name = "Essai"
[api]
listen = "127.0.0.1:{port}"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{entree}"
{sortie_fichier}[pipeline.station]
station_id = 0
llh = {LLH}
frame = "RGF93"
[[hub]]
url = "http://127.0.0.1:{hub.server_port}"
token_file = "jeton"
pipeline = "base"
telemetry = {str(telemetrie).lower()}
reports = false
metadata = false
[notify]
webhook = "http://127.0.0.1:{hub.server_port}/avis"
""" + (f'min_level = "{niveau}"\n' if niveau else ""))
        with journal.open("wb") as sortie:
            p = subprocess.Popen([*prefixe, programme, "-c", cfg], cwd=rep, stdout=sortie, stderr=subprocess.STDOUT,
                                 env=dict(PATH=os.environ["PATH"], HOME=dossier, STATION_BASE_DIR=dossier))
        try:
            attendre(lambda: api("status")[0] == 200, 90, "page ouverte")
            yield hub, cfg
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
        if telemetrie:
            assert p.returncode == 0, (p.returncode, journal.read_text(errors="replace")[-2000:])


def refusee(corps, code):
    r = api("correction/apply", corps)
    assert (r[0], r[1]["code"]) == (409, code), r
    assert cfg.read_bytes() == avant and not hub.declarations


def appliquee(corps):
    code, r = api("correction/apply", corps)
    assert code == 202 and r["applied"] and hub.declarations == 1, (code, r)
    assert p.wait(60) == 76 and cfg.read_bytes() != avant


def essai_reserve(simulateur):
    """Petit disque jetable. Aucun remplissage du dossier de la machine."""
    with tempfile.TemporaryDirectory() as dossier:
        disque = Path(dossier)
        subprocess.run(["mount", "-t", "tmpfs", "-o", "size=32m", "tmpfs", disque], check=True)
        try:
            v = os.statvfs(disque)
            assert v.f_blocks * v.f_frsize == 32 << 20 and os.path.ismount(disque)
            lest = disque / "lest"
            with lest.open("wb") as fd:
                os.posix_fallocate(fd.fileno(), 0, 31 << 20)
            with socket.socket() as s:
                s.bind(("127.0.0.1", 0))
                entree = s.getsockname()[1]
            source = subprocess.Popen([simulateur, "rtcm", "11", str(entree)], stdout=subprocess.DEVNULL)
            try:
                with station(None, telemetrie=True, fonctions=["recording"], entree=entree, disque=disque) as (hub, _):
                    def recu(etat):
                        return next((r["recording"] for r in hub.releves if r.get("recording", {}).get("state") == etat), None)

                    attendre(lambda: recu("paused"), 100, "réserve non signalée")
                    pause = recu("paused")
                    assert set(pause) == {"state", "reason", "free_bytes"} and pause["reason"] == "space", pause
                    assert type(pause["free_bytes"]) is int and 0 <= pause["free_bytes"] <= 1 << 20, pause
                    print(json.dumps(pause, sort_keys=True), flush=True)
                    lest.unlink()
                    attendre(lambda: recu("writing"), 150, "reprise non signalée")
                    reprise = recu("writing")
                    assert set(reprise) == {"state", "free_bytes"} and reprise["free_bytes"] > 16 << 20, reprise
                    assert any(f.is_file() and f.stat().st_size for f in disque.rglob("*")), "aucune donnée sur le disque"
                    print(json.dumps(reprise, sort_keys=True), flush=True)
            finally:
                source.terminate()
                source.wait(15)
        finally:
            subprocess.run(["umount", disque], check=True)


if len(sys.argv) == 5 and sys.argv[3] == "--reserve":
    essai_reserve(Path(sys.argv[4]).resolve())
    sys.exit(0)


with station(None) as (hub, cfg):
    # Le message « info » est lu avant l'autre : s'il devait partir, il serait déjà là, ou compté avec lui.
    attendre(lambda: ("hub.operator", "warning", "entretien ce soir") in hub.avis, 60, "message de l'opérateur non reçu")
    assert not [x for x in hub.avis if x[1] == "info"], hub.avis
    vus = [(x["level"], x["message"]) for x in api("status")[1]["hub_notices"] if x["kind"] == "message"]
    assert sorted(vus) == [("info", "bonne journée"), ("warning", "entretien ce soir")], vus
    print("Messages de l'opérateur : les deux sur la page, l'avertissement seul envoyé (niveau d'origine).")

    avant = cfg.read_bytes()
    corps = {"pipeline": "base", "delta_enu_m": DELTA}
    # Hub qui n'indique pas son repère : la page le dit et demande de vérifier.
    attendre(avis_corrige, 60, "correction proposée")
    x = avis_corrige()
    assert x["align"] and x["frame_check"] and x["ref_frame"] == "", x
    refusee(corps, "frame_unconfirmed")
    # Hub qui l'indique : refus s'il diffère, même confirmé.
    hub.repere = "ITRF2020"
    refusee({**corps, "frame_checked": True}, "frame_mismatch")
    print("Repères inconnus ou différents : position inchangée.")
    # Origine de l'écart absente ou inconnue : même vérification, pour un petit écart aussi.
    hub.repere, hub.ecart = None, PETIT
    for hub.origine in (None, "autre"):
        refusee({**corps, "delta_enu_m": PETIT}, "frame_unconfirmed")
    hub.origine = "network+hub_reference"
    refusee({**corps, "delta_enu_m": PETIT, "frame_checked": True}, "correction_pending")
    print("Origine de l'écart inconnue : vérification demandée.")
    hub.ecart, hub.origine = DELTA, "hub_reference"
    appliquee({**corps, "frame_checked": True})
    print("Repère vérifié par l'utilisateur : correction appliquée.")

with station("info", origine="network", messages=[("info", "bonne journée")]) as (hub, cfg):
    attendre(lambda: ("hub.operator", "info", "bonne journée") in hub.avis, 60, "message non reçu")
    print("Niveau « Tout » : message d'information envoyé.")
    avant = cfg.read_bytes()
    # Grand écart mesuré entre stations voisines : la page reçoit de quoi poser la question.
    attendre(lambda: api("status")[1]["hubs"][0].get("alignment_large"), 60, "écart proposé")
    assert api("status")[1]["hubs"][0]["alignment_frame_check"] == {"hub": ""}
    refusee({"pipeline": "base", "delta_enu_m": DELTA}, "frame_unconfirmed")
    hub.ecart = PETIT
    appliquee({"pipeline": "base", "delta_enu_m": PETIT})
    print("Écart entre voisines : question si l'écart est grand, aucune s'il est petit.")

# Négociation sur /meta même en l’absence de fenêtre d’analyse, sans réglage supplémentaire sur la Station.
with station(None, telemetrie=True) as (hub, cfg):
    attendre(lambda: hub.releves, 90, "télémétrie vers un hub ancien")
    assert "recording" not in hub.releves[0], hub.releves[0].keys()
    print("Ancien hub : télémétrie inchangée.")

with station(None, telemetrie=True, fonctions=["recording"]) as (hub, cfg):
    attendre(lambda: hub.releves, 90, "télémétrie vers un hub qui annonce la fonction")
    assert hub.statuts and all(b - a >= 29.9 for a, b in zip(hub.statuts, hub.statuts[1:])), hub.statuts
    assert len(hub.conseils) == 1, hub.conseils
    assert hub.releves[0].get("mountpoint") == "CT01"
    assert hub.releves[0].get("recording") == {"state": "off"}, hub.releves[0].get("recording")
    print("Hub compatible : aucun enregistrement configuré, aucune mesure de disque inventée.")

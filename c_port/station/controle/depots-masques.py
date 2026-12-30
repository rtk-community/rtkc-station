# SPDX-License-Identifier: AGPL-3.0-or-later
"""Dépôts d'envoi (enregistrements et sauvegarde) : jamais nommés à un visiteur sans session, ni dans le rapport de
diagnostic. Le formulaire garde celui qu'il ne voit pas. Même espace réseau privé que gestes-proteges.py.
"""
from pathlib import Path
import json
import runpy
import tempfile
import tomllib

O = runpy.run_path(str(Path(__file__).resolve().parent / "gestes-proteges.py"))
appel, service, APPAREIL, MDP = (O[k] for k in ("appel", "service", "APPAREIL", "MDP"))
L = runpy.run_path(str(Path(__file__).resolve().parent / "lecture-protegee.py"))
AUTRE, UN = "192.168.50.71", "/api/settings/apply"
CONFIG = """version = 1
[api]
listen = "0.0.0.0:18080"
[backup]
dir = "copies"
recipients = ["age1ql3z7hjy54pw3hyww5ayyfg7zqgvc7w3j2elw8zmrj2kg5sfn9aqmcac8p"]
remote = "TEMOIN_COPIE:TEMOIN_CHEMIN/copies"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:9"
[[pipeline.output]]
kind = "rinex"
dir = "archives"
push = "TEMOIN_DEPOT:TEMOIN_DOSSIER/base"
"""
ENVOI = {"at_utc": "2026-01-01T00:00:00Z", "pipeline": "base", "ok": False, "files": ["a.rnx"], "remote": "TEMOIN_DEPOT:TEMOIN_DOSSIER/base",
         "error": "TEMOIN_DEPOT: introuvable"}


def temoins(texte):
    return "TEMOIN_" in (texte if isinstance(texte, str) else json.dumps(texte))


def poser(d):
    (d / "station.toml").write_text(CONFIG)
    (d / "station.toml.avant-reglage-20260101T000000Z-essai").write_text(CONFIG.replace("base\"\n[[pipeline.input", "avant\"\n[[pipeline.input"))
    (d / "archives").mkdir(exist_ok=True)
    (d / "push.jsonl").write_text(json.dumps(ENVOI) + "\n")


def principal():
    O["reseau"]()
    with tempfile.TemporaryDirectory() as temp:
        d = Path(temp)
        poser(d)
        cookie = None
        for etape in ("sans mot de passe", "mot de passe choisi"):
            with service(d):
                if etape == "mot de passe choisi":
                    cookie = appel(APPAREIL, "/api/login/setup", {"password": MDP}, code=200)[2]
                for route, (s, texte) in L["balayer"](AUTRE).items():
                    assert not temoins(texte), (etape, route, texte[:300])
                sortie = appel(AUTRE, "/api/config", code=200)[1]["pipeline"][0]["output"][0]
                assert sortie["push_masked"] and "push" not in sortie, sortie
                sortie = appel(AUTRE, "/api/settings", code=200)[1]["pipelines"][0]["outputs"][0]
                assert sortie["push_masked"] and "push" not in sortie, sortie
                assert appel(AUTRE, "/api/records/push", code=200)[1]["outputs"][0]["push"], "l'envoi est réglé"
        with service(d):
            for route in ("/api/diagnostics/report.txt", "/api/system/technical-report"):
                r = appel(APPAREIL, route, cookie=cookie, code=200)[1]
                assert not temoins(r.decode(errors="replace") if isinstance(r, bytes) else r), route
            r = appel(APPAREIL, "/api/config", cookie=cookie, code=200)[1]
            assert r["pipeline"][0]["output"][0]["push"] == "TEMOIN_DEPOT:TEMOIN_DOSSIER/base", r
        print("dépôts : masqués sans session et dans les rapports, visibles une fois connecté", flush=True)

        (d / "secrets/ui-password").unlink()
        change = {"op": "recording_set", "pipeline": "base", "index": 0, "kind": "rinex", "dir": "archives", "keep_days": 12}
        for plus, attendu in (({"keep_push": True}, "TEMOIN_DEPOT:TEMOIN_DOSSIER/base"), ({}, None),
                              ({"push": "autre:ici", "keep_push": True}, "autre:ici")):
            poser(d)
            with service(d) as p:
                appel(AUTRE, UN, {"change": {**change, **plus}}, code=202)
                p.wait(timeout=60)
            o = tomllib.loads((d / "station.toml").read_text())["pipeline"][0]["output"][0]
            assert o.get("push") == attendu and o["keep_days"] == 12, (plus, o)
        print("formulaire : dépôt masqué gardé, changé ou retiré", flush=True)


if __name__ == "__main__":
    principal()

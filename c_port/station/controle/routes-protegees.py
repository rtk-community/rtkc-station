# SPDX-License-Identifier: AGPL-3.0-or-later
"""Mot de passe choisi, accès local libre : regarder reste permis, mais toute route qui écrit demande une session.

Les routes sont lues dans la table de st_api.c : une route ajoutée est essayée sans rien écrire ici, et seule la
liste OUVERTES peut la laisser sans session. Même espace réseau privé que gestes-proteges.py.
"""
from pathlib import Path
import re
import runpy
import tempfile

ICI = Path(__file__).resolve().parent
O = runpy.run_path(str(ICI / "gestes-proteges.py"))
appel, service, APPAREIL, MDP, CLE = (O[k] for k in ("appel", "service", "APPAREIL", "MDP", "CLE"))
AUTRE = "192.168.50.71"

TABLE = (ICI.parents[1] / "station-reseau/src/st_api.c").read_text().split("static const route_t ROUTES[] = {", 1)[1].split("\n};", 1)[0]
LIGNES = re.findall(r'\{"([^"]+)",\s*(\w+),\s*(\w+),\s*(\w+),\s*"([^"]+)"\}', TABLE)
assert len(LIGNES) == TABLE.count('{"/') >= 100, (len(LIGNES), TABLE.count('{"/'))
ECRITURES = [(r, m) for r, _, p, d, _ in LIGNES for m, f in (("POST", p), ("DELETE", d)) if f != "nullptr"]
assert len(ECRITURES) >= 45, ECRITURES
# Se connecter, se déconnecter, et lire des coordonnées tapées : rien n'est changé sur la Station.
OUVERTES = {"/api/login", "/api/login/setup", "/api/login/forgot", "/api/login/reset", "/api/logout", "/api/position/parse"}

CONFIG = """version = 1
[api]
listen = "0.0.0.0:18080"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:9"
[[pipeline.output]]
kind = "file"
dir = "archives"
"""
# Réglages courants, avec un corps que la Station accepterait.
REGLAGES = {
    "nom": {"op": "station_name", "name": "Autre"},
    "caster": {"op": "caster_set", "pipeline": "base", "host": "127.0.0.1", "port": 9, "mountpoint": "ESSAI", "password": "essai"},
    "caster local": {"op": "local_set", "pipeline": "base", "kind": "ntrip_caster", "listen": "127.0.0.1:18099", "mountpoint": "ESSAI"},
    "enregistrement": {"op": "recording_set", "pipeline": "base", "index": 0, "kind": "rtcm", "dir": "ailleurs"},
    "sortie retirée": {"op": "caster_remove", "pipeline": "base", "index": 0},
    "sortie en pause": {"op": "output_enable", "pipeline": "base", "index": 0, "enabled": False},
    "position": {"op": "position_set", "pipeline": "base", "lat": 48.0, "lon": 2.0, "h": 100.0},
}
GESTES = {
    "effacement": ("/api/records/delete", {"pipeline": "base", "index": 0, "path": "20260101"}),
    "relance": ("/api/system/restart", {}),
    "extinction": ("/api/system/power", {"action": "poweroff"}),
    "mise à jour en ligne": ("/api/update/online/install", {}),
    "protection locale": ("/api/login/local", {"required": True}),
    "appairage": ("/api/pairing/poll", {}),
    "envois": ("/api/records/push/retry", {}),
}


def contenu(d):
    return {str(p.relative_to(d)): p.read_bytes() for p in sorted(d.rglob("*"))
            if p.is_file() and (p.name.startswith("station.toml") or p.suffix in (".json", ".rtcm3") or "secrets" in p.parts)
            and p.name != "sessions.json"}


def ferme(visiteur, route, corps, methode, attendu="session_required"):
    s, r, _ = appel(visiteur, route, corps, methode=methode)
    assert s == 401 and r["code"] == attendu, (visiteur, methode, route, s, r)


def principal():
    O["reseau"]()
    with tempfile.TemporaryDirectory() as temp:
        d = Path(temp)
        (d / "station.toml").write_text(CONFIG)
        (d / "archives/20260101").mkdir(parents=True)
        (d / "archives/20260101/00.rtcm3").write_bytes(b"essai")
        with service(d):
            cookie = appel(APPAREIL, "/api/login/setup", {"password": MDP}, code=200)[2]
            assert appel(AUTRE, "/api/login", code=200)[1]["local_access"]
            avant = contenu(d)
            assert "archives/20260101/00.rtcm3" in avant
            for route, methode in ECRITURES:
                if route in OUVERTES:
                    continue
                # Un corps vide, un objet, un corps illisible : le droit est jugé avant le contenu.
                for corps in (b"", {}, b"{"):
                    ferme(AUTRE, route, corps, methode)
                ferme("10.20.30.4", route, {}, methode, "login_required")
            for nom, change in REGLAGES.items():
                ferme(AUTRE, "/api/settings/apply", {"change": change}, "POST")
                ferme(AUTRE, "/api/vigie/settings/apply", {"changes": [change]}, "POST")
            for route, corps in GESTES.values():
                ferme(AUTRE, route, corps, "POST")
            assert contenu(d) == avant
            # Les routes ouvertes ne répondent jamais « session demandée » et ne changent rien non plus.
            for route in sorted(OUVERTES):
                s, r, _ = appel(AUTRE, route, {})
                assert not (s == 401 and r["code"] == "session_required"), (route, r)
            assert contenu(d) == avant
            assert {r for r, m in ECRITURES if m == "POST"} >= OUVERTES
            print(len(ECRITURES) - len(OUVERTES), "écritures fermées sans session,", len(OUVERTES), "ouvertes", flush=True)

            # Regarder reste libre.
            for route in ("/api/status", "/api/config", "/api/settings", "/api/records", "/api/monitor", "/api/vigie"):
                appel(AUTRE, route, code=200)

            # Appareils connectés : la liste et la fermeture des autres demandent une session.
            assert appel(AUTRE, "/api/login", code=200)[1]["sessions"] == []
            second = appel(ROUTEUR, "/api/login", {"password": MDP}, code=200)[2]
            vus = appel(APPAREIL, "/api/login", cookie=cookie, code=200)[1]["sessions"]
            assert len(vus) == 2, vus
            for corps in ({"all": True}, *({"id": s["id"]} for s in vus)):
                ferme(AUTRE, "/api/logout", corps, "POST")
            r = appel(AUTRE, "/api/logout", {}, code=200)[1]  # sans session, il n'y a que la sienne à fermer
            assert r["revoked"] == 0 and r["sessions"] == [], r
            assert len(appel(APPAREIL, "/api/login", cookie=cookie, code=200)[1]["sessions"]) == 2
            appel(ROUTEUR, "/api/logout", {}, cookie=second, code=200)
            assert len(appel(APPAREIL, "/api/login", cookie=cookie, code=200)[1]["sessions"]) == 1
            troisieme = appel(ROUTEUR, "/api/login", {"password": MDP}, code=200)[2]
            autre = next(s["id"] for s in appel(APPAREIL, "/api/login", cookie=cookie, code=200)[1]["sessions"] if not s["current"])
            assert appel(APPAREIL, "/api/logout", {"id": autre}, cookie=cookie, code=200)[1]["revoked"] == 1
            assert appel(ROUTEUR, "/api/status", cookie=troisieme, code=200)[1].get("logged_in") is False
            print("sessions : liste et fermeture des autres réservées aux appareils connectés", flush=True)

            # Avec la session, le même réglage passe.
            appel(APPAREIL, "/api/settings/apply", {"change": REGLAGES["nom"]}, cookie=cookie, code=202)
            assert 'name = "Autre"' in (d / "station.toml").read_text()
        with service(d):
            ferme(AUTRE, "/api/login/local", {"required": False}, "POST")
            assert appel(APPAREIL, "/api/login/local", {"required": True}, cookie=cookie, code=200)[1]["local_password"]
        print("avec la session : réglage et protection locale changés", flush=True)


ROUTEUR = O["ROUTEUR"]
if __name__ == "__main__":
    principal()

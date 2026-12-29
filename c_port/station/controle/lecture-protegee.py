# SPDX-License-Identifier: AGPL-3.0-or-later
"""Lecture de la page : adresses d'alerte et courriels masqués, session demandée dès qu'un mot de passe
existe hors de l'accès local libre. Même espace réseau privé et mêmes visiteurs que gestes-proteges.py.
"""
import json
from pathlib import Path
import re
import runpy
import socketserver
import tempfile
import threading
import time
import tomllib

ICI = Path(__file__).resolve().parent
O = runpy.run_path(str(ICI / "gestes-proteges.py"))
appel, service, APPAREIL, MDP = O["appel"], O["service"], O["APPAREIL"], O["MDP"]

SOURCE = (ICI.parents[1] / "station-reseau/src/st_api.c").read_text()
ROUTES = sorted(set(re.findall(r'\{"(/api/[^"]*)",\s*[a-zA-Z_]\w*,[^\n]*"[^"]*GET[^"]*"', SOURCE)))
assert len(ROUTES) >= 50, ROUTES

COPIE = "station.toml.avant-reglage-20260101T000000Z-essai"
NOTIFY = """[notify]
webhook = "https://alerte.invalid/%(x)s_WEBHOOK"
ntfy = "https://ntfy.invalid/%(x)s_SUJET"
email_to = "%(x)s_A@example.invalid, %(x)s_B@example.invalid"
email_from = "%(x)s_DE@example.invalid"
email_user = "%(x)s_COMPTE@example.invalid"
email_smtp = "smtp://127.0.0.1:9"
"""
CONFIG = """version = 1
[api]
listen = "0.0.0.0:18080"
[station]
name = "TEMOIN_NOM"
%(notify)s
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:9"
[[pipeline.output]]
kind = "file"
dir = "archives"
"""


def visible(texte):
    return re.findall(r"TEMOIN_(?!NOM)\w+|ANCIEN_\w+", texte if isinstance(texte, str) else json.dumps(texte, ensure_ascii=False))


def balayer(visiteur, cookie=None):
    """Réponses de chaque lecture : {route: (statut, texte)}."""
    vues = {}
    for route in (*ROUTES, f"/api/settings/copy-diff?name={COPIE}", "/api/diagnostics/logs?source=service",
                  "/api/records/file?pipeline=base&index=0&path=20260101/00.rtcm3"):
        s, r, _ = appel(visiteur, route, cookie=cookie)
        vues[route] = s, r.decode(errors="replace") if isinstance(r, bytes) else json.dumps(r, ensure_ascii=False)
    return vues


def sante(visiteur, avec=None):
    """/health garde son motif, en clair et sans connexion : le script de mise à jour le lit."""
    s, r, _ = appel(visiteur, "/health")
    assert s in (200, 503) and set(r) == {"ok", "health", "reason"}, (visiteur, s, r)
    assert isinstance(r["reason"], str) and r["reason"].strip() and '"' not in r["reason"], (visiteur, r)
    assert not visible(r) and "TEMOIN" not in r["reason"], (visiteur, r)
    if avec:  # même motif que pour un visiteur connecté
        assert r["reason"] == appel(visiteur, "/api/status", cookie=avec, code=200)[1]["health_reason"], (visiteur, r)


def ferme(visiteur, cookie=None):
    """Seuls l'état minimal et la connexion restent lisibles."""
    ouvertes = {"/api/login", "/api/status"}
    for route, (s, t) in balayer(visiteur).items():
        assert s == (200 if route in ouvertes else 401), (visiteur, route, s, t[:200])
        assert not visible(t) and "TEMOIN" not in t, (route, t[:300])
    assert appel(visiteur, "/api/config", methode="HEAD")[0] == 401
    etat = appel(visiteur, "/api/status", code=200)[1]
    assert set(etat) == {"health", "login_configured", "has_session", "local_access", "logged_in", "pipelines"}, etat
    assert [set(p) for p in etat["pipelines"]] == [{"state"}], etat
    sante(visiteur, cookie)
    for page in ("/vigie/connexion.html", "/vigie/composants.js"):
        appel(visiteur, page, code=200)
    appel(visiteur, "/api/login", {"password": "pas-le-bon"}, code=403)


# Lectures qui demandaient déjà le droit de changer les réglages.
PRIVEES = {"/api/pairing/discover", "/api/system/technical-report", "/api/update/online", "/api/vigie/access",
           "/api/vigie/mots-de-passe", "/api/vigie/restauration"}


def lisible(visiteur, cookie=None, local=True):
    vues = balayer(visiteur, cookie)
    fermees = {r for r, (s, _) in vues.items() if s == 401}
    assert fermees == (set() if cookie else {"/api/vigie/sauvegarde"} | (set() if local else PRIVEES)), fermees
    return vues


def notify(dossier):
    return tomllib.loads((dossier / "station.toml").read_text())["notify"]


def trame():
    """Une trame RTCM 3 de type 1005, somme de contrôle comprise."""
    c = b"\xd3\x00\x13" + (1005 << 4).to_bytes(2, "big") + bytes(17)
    s = 0
    for octet in c:
        s ^= octet << 16
        for _ in range(8):
            s = (s << 1) ^ (0x1864CFB if s & 0x800000 else 0)
    return c + (s & 0xFFFFFF).to_bytes(3, "big")


class Source(socketserver.BaseRequestHandler):
    def handle(self):
        try:
            while True:
                self.request.sendall(trame())
                time.sleep(.2)
        except OSError:
            pass


def reception(d):
    """L'état donné sans connexion dit que le récepteur est reçu, sous la forme que lit install.sh."""
    source = socketserver.ThreadingTCPServer(("127.0.0.1", 0), Source)
    source.daemon_threads = True
    threading.Thread(target=source.serve_forever, daemon=True).start()
    t = (d / "station.toml").read_text()
    installation = (Path(__file__).resolve().parents[3] / "deploy/station/install.sh").read_text()
    motif = re.search(r"/api/status\" 2>/dev/null \| grep -q '([^']+)'", installation)[1]
    (d / "station.toml").write_text(t.replace("127.0.0.1:9\"\n[[pipeline.output]]", f"127.0.0.1:{source.server_address[1]}\"\n[[pipeline.output]]"))
    with service(d):
        fin = time.monotonic() + 60
        while True:
            brut = appel("127.0.0.1", "/api/status", code=200)[1]
            assert set(brut) == {"health", "login_configured", "has_session", "local_access", "logged_in", "pipelines"}, brut
            if motif in json.dumps(brut, separators=(",", ":")):
                break
            assert time.monotonic() < fin, brut
            time.sleep(.2)
    print("sans connexion : l'état minimal dit que le récepteur est reçu", flush=True)


def principal():
    O["reseau"]()
    with tempfile.TemporaryDirectory() as temp:
        d = Path(temp)
        (d / "station.toml").write_text(CONFIG % {"notify": NOTIFY % {"x": "TEMOIN"}})
        (d / COPIE).write_text(CONFIG % {"notify": NOTIFY % {"x": "ANCIEN"}})
        (d / "archives/20260101").mkdir(parents=True)
        (d / "archives/20260101/00.rtcm3").write_bytes(b"essai")
        with service(d) as p:
            for visiteur in (APPAREIL, "10.20.30.4"):
                for route, (_, t) in lisible(visiteur, local=visiteur == APPAREIL).items():
                    assert not visible(t), (visiteur, route, visible(t))
            lignes = appel(APPAREIL, f"/api/settings/copy-diff?name={COPIE}", code=200)[1]["lines"]
            assert {"k": "+", "l": "webhook = •••"} in lignes, lignes
            canaux = appel(APPAREIL, "/api/settings", code=200)[1]["notify"]["channels"]
            champs = ("ntfy", "webhook", "email_to", "email_from", "email_user")
            assert all(canaux[c + "_masked"] is True and c not in canaux for c in champs), canaux
            assert appel(APPAREIL, "/api/vigie/sauvegarde?name=" + COPIE, code=401)[1]["code"] == "session_required"
            # Un réglage fait depuis la vue masquée garde les adresses en place.
            avant = notify(d)
            appel(APPAREIL, "/api/settings/apply", {"change": {
                "op": "notify_set", "quiet_s": 45, "email_smtp": "smtp://127.0.0.1:9", **{"keep_" + c: True for c in champs}}}, code=202)
            assert notify(d) == {**avant, "quiet_s": 45, "min_level": "warning"}, notify(d)
            p.wait(timeout=60)
        print("sans session : aucune adresse d'alerte ni courriel dans", len(ROUTES), "lectures", flush=True)
        with service(d) as p:
            cookie = appel(APPAREIL, "/api/login/setup", {"password": MDP, "proof": "https://alerte.invalid/TEMOIN_WEBHOOK"}, code=200)[2]
            autre = "192.168.50.71"
            for route, (_, t) in lisible(autre).items():
                assert not visible(t), (route, visible(t))
            for visiteur in ("10.20.30.4", O["ROUTEUR"], "127.0.0.1"):
                ferme(visiteur, cookie)
            ck = appel("10.20.30.4", "/api/login", {"password": MDP}, code=200)[2]
            vues = lisible("10.20.30.4", ck)
            assert "TEMOIN_WEBHOOK" in vues["/api/settings"][1] and "ANCIEN_WEBHOOK" in vues[f"/api/settings/copy-diff?name={COPIE}"][1]
            # Le rapport se transmet : masqué même pour son auteur connecté.
            assert vues["/api/diagnostics/report.txt"][0] == 200 and not visible(vues["/api/diagnostics/report.txt"][1])
            appel("10.20.30.4", "/api/records/file?pipeline=base&index=0&path=20260101/00.rtcm3", cookie=ck, code=200)
            print("mot de passe choisi : lecture ouverte au réseau local, connexion demandée ailleurs", flush=True)
            appel(APPAREIL, "/api/login/local", {"required": True}, cookie=cookie, code=200)
            for visiteur in (autre, "127.0.0.1"):
                ferme(visiteur, cookie)
            lisible(autre, cookie)
            print("protection locale : connexion demandée à tous", flush=True)
        reception(d)


if __name__ == "__main__":
    principal()

# SPDX-License-Identifier: AGPL-3.0-or-later
"""Station en service, sans récepteur. Requêtes de simulation sur la boucle locale."""
import base64
import hashlib
import http.client
import json
import os
from pathlib import Path
import re
import shlex
import socket
import subprocess
import sys
import tempfile
import time

programme = Path(sys.argv[1]).resolve()
prefixe = shlex.split(sys.argv[2]) if len(sys.argv) > 2 else []
source = (Path(__file__).resolve().parents[2] / "station-reseau/src/st_api.c").read_text()
routes = sorted(set(re.findall(r'\{"(/[^"]*)",\s*[a-zA-Z_]\w*,[^\n]*"[^"]*GET[^"]*"', source)))
assert len(routes) >= 50, routes
masquer = "/api/vigie/demarrage/masquer"


def appel(route, code=None, contenu=None, **entetes):
    h = http.client.HTTPConnection("127.0.0.1", port, timeout=40)
    if contenu is not None:
        entetes.setdefault("Content-Type", "application/json")
    try:
        h.request("GET" if contenu is None else "POST", route, contenu, entetes)
        r = h.getresponse()
        corps = r.read()
        assert 100 <= r.status < 500 and (code is None or r.status == code), (route, r.status, corps[:200])
        if route == "/":
            assert r.status == 302 and r.getheader("Location") == "/vigie/accueil.html"
        if "application/json" in r.getheader("Content-Type", ""):
            return json.loads(corps)
        return corps
    finally:
        h.close()


def balayer():
    for route in routes:
        appel(route)
    assert appel("/api/settings", 200)["pipelines"] == []
    assert appel("/api/status", 200)["logged_in"]
    assert appel("/api/vigie", 200)["detectes"] == []
    assert appel("/vigie/accueil.html", 200)
    print(len(routes), "routes GET sur une Station sans chaîne", flush=True)


def verifier():
    assert appel("/api/vigie", 200)["demarrage"] == {"masque": False}
    assert appel("/api/login", 200)["local_access"]
    appel("/api/login/local", 422, '{"required":true}')
    for nom in ("X-Forwarded-For", "X-Real-IP", "Forwarded"):
        h = {nom: "127.0.0.1"}
        assert appel("/api/login", 200, **h)["remote_blocked"]
        appel(masquer, 401, "{}", **h)
        appel("/api/vigie/mots-de-passe", 401, **h)
    etrangere = "http://exemple.invalid"
    for h in ({"Origin": etrangere}, {"Host": "exemple.invalid"},
              {"Sec-Fetch-Site": "cross-site"}, {"Origin": etrangere, "Content-Type": "application/x-www-form-urlencoded"}):
        appel(masquer, 403, "{}", **h)
    appel("/api/login", 403, Upgrade="websocket", Connection="Upgrade", Origin=etrangere)
    assert appel("/api/vigie", 200)["demarrage"] == {"masque": False}
    appel(masquer, 200, "{}", Origin=f"http://127.0.0.1:{port}")
    assert appel("/api/vigie", 200)["demarrage"] == {"masque": True}
    appel(masquer, 200, "{}")  # ni Origin ni Sec-Fetch-Site
    appel("/api/vigie/mots-de-passe", 200)
    cfg = rep / "station.toml"
    original = cfg.read_bytes()
    for faux in ("null", "[]", "false", '{"required":null}', '{"required":0}', '{"required":[]}', '{"required":'):
        appel("/api/login/local", 422 if faux.endswith("}") or faux in ("null", "[]", "false") else 400, faux)
    # Le cinquième ajout doit faire refuser tout le lot, même depuis l’Accueil vide.
    ajouts = [{"op": "receiver_add", "id": f"base{k}",
               "input": {"kind": "tcp", "address": f"127.0.0.1:{5020 + k}"}} for k in range(5)]
    refus = appel("/api/vigie/settings/apply", 422, json.dumps({"changes": ajouts}))
    assert refus["code"] == "settings_refused" and "quatre récepteurs au plus" in str(refus), refus
    # Un import TOML doit respecter la même limite, avant toute confirmation.
    def copie(n):
        toml = "version = 1\n" + "".join(
            f'[[pipeline]]\nid="base{k}"\n[[pipeline.input]]\nkind="tcp"\naddress="127.0.0.1:{5020 + k}"\n'
            for k in range(n))
        return json.dumps({"file_b64": base64.b64encode(toml.encode()).decode("ascii")})

    route = "/api/vigie/restauration/apercu"
    appel(route, 200, copie(4))
    assert "quatre récepteurs au plus" in str(appel(route, 422, copie(5)))
    assert cfg.read_bytes() == original and not (rep / "acces-local.json").exists()


with tempfile.TemporaryDirectory() as dossier:
    rep = Path(dossier)
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    vide = rep / "materiel-simule"
    vide.mkdir()
    env = dict(PATH=os.environ["PATH"], HOME=dossier, STATION_LISTEN=f"127.0.0.1:{port}",
               STATION_DEV_DIR=str(vide), STATION_SYS_DIR=str(vide), STATION_SERIAL_BY_ID=str(vide),
               STATION_SERIAL_BY_PATH=str(vide), STATION_BASE_DIR=dossier)
    duree = float(os.getenv("ST_TEST_DUREE", "0"))
    if duree >= 75:
        # Simuler le marqueur du lanceur, sans installer ou exécuter un autre programme.
        pending = rep / "bin/pending.json"
        pending.parent.mkdir()
        pending.write_text(json.dumps(dict(update_id=0, origin="manual", version="9.9.9",
                                           sha256=hashlib.sha256(programme.read_bytes()).hexdigest(), attempts=1)))
    with (rep / "journal").open("wb") as sortie:
        p = subprocess.Popen([*prefixe, programme, "-c", rep / "station.toml"], cwd=rep,
                             stdout=sortie, stderr=subprocess.STDOUT, env=env)
        try:
            fin = time.monotonic() + 90
            while True:
                try:
                    appel("/api/status", 200)
                    break
                except ConnectionRefusedError:
                    if p.poll() is not None or time.monotonic() > fin:
                        raise
                    time.sleep(.05)
            debut = time.monotonic()
            balayer()
            verifier()
            if duree:
                time.sleep(max(0, debut + duree - time.monotonic()))
                balayer()
                if duree >= 75:
                    assert not pending.exists() and list((rep / "bin/history").glob("*pending*.json"))
                    print("Mise à jour de la Station vide confirmée et archivée", flush=True)
            print("Accès local, refus relayés, hôte, origine, formulaire et WebSocket vérifiés", flush=True)
        finally:
            p.terminate()
            p.wait(timeout=60)
            if p.returncode:
                print((rep / "journal").read_text(errors="replace")[-3000:])
                raise AssertionError(("arrêt", p.returncode))

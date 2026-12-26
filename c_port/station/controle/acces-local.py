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
import tomllib
from contextlib import contextmanager
from datetime import datetime, timedelta

programme = Path(sys.argv[1]).resolve()
prefixe = shlex.split(sys.argv[2]) if len(sys.argv) > 2 else []
source = (Path(__file__).resolve().parents[2] / "station-reseau/src/st_api.c").read_text()
routes = sorted(set(re.findall(r'\{"(/[^"]*)",\s*[a-zA-Z_]\w*,[^\n]*"[^"]*GET[^"]*"', source)))
assert len(routes) >= 50, routes
masquer = "/api/vigie/demarrage/masquer"


def appel(route, code=None, contenu=None, brut=False, **entetes):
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
        if not brut and "application/json" in r.getheader("Content-Type", ""):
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
    # L'accès local initial ne doit pas permettre de se bloquer dehors.
    cfg = rep / "station.toml"
    original = cfg.read_bytes()
    lecture = {"op": "ui_read_protect", "enabled": True}
    for route, corps in (("/api/settings/apply", {"change": lecture}),
                         ("/api/vigie/settings/apply", {"changes": [lecture]})):
        assert appel(route, 422, json.dumps(corps))["code"] == "password_required"
        assert cfg.read_bytes() == original and not appel("/api/login", 200)["read_protected"]
    for nom in ("X-Forwarded-For", "X-Real-IP", "Forwarded", "X-Forwarded-Proto",
                "X-Forwarded-Host", "X-Forwarded-Server", "Via", "CF-Connecting-IP",
                "True-Client-IP", "X-Client-IP"):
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
    for faux in ("null", "[]", "false", '{"required":null}', '{"required":0}', '{"required":[]}', '{"required":'):
        appel("/api/login/local", 422 if faux.endswith("}") or faux in ("null", "[]", "false") else 400, faux)
    # Le cinquième ajout doit faire refuser tout le lot, même depuis l’Accueil vide.
    ajouts = [{"op": "receiver_add", "id": f"base{k}",
               "input": {"kind": "tcp", "address": f"127.0.0.1:{5020 + k}"}} for k in range(5)]
    refus = appel("/api/vigie/settings/apply", 422, json.dumps({"changes": ajouts}))
    assert refus["code"] == "settings_refused" and "quatre récepteurs au plus" in str(refus), refus
    # La limite d'ajout ne s'applique pas aux anciennes configurations.
    def copie(n):
        toml = "version = 1\n" + "".join(
            f'[[pipeline]]\nid="base{k}"\n[[pipeline.input]]\nkind="tcp"\naddress="127.0.0.1:{5020 + k}"\n'
            for k in range(n))
        return json.dumps({"file_b64": base64.b64encode(toml.encode()).decode("ascii")})

    route = "/api/vigie/restauration/apercu"
    appel(route, 200, copie(4))
    appel(route, 200, copie(5))
    assert cfg.read_bytes() == original and not (rep / "acces-local.json").exists()


@contextmanager
def service():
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
            yield p
        finally:
            if p.poll() is None:
                p.terminate()
                p.wait(timeout=60)
            if p.returncode not in (0, 76):
                print((rep / "journal").read_text(errors="replace")[-3000:])
                raise AssertionError(("arrêt", p.returncode))


def date_evenement(titre):
    etats = appel("/api/journal/etats", 200)["entries"]
    dates = [e["at_utc"] for e in etats if e["title"] == titre]
    assert dates and datetime.fromisoformat(dates[-1]).utcoffset() == timedelta(0), dates


def anciennes(n):
    # Seulement des adresses de la boucle locale dans l'espace réseau isolé.
    texte = "version = 1\n[api]\nlisten='127.0.0.1:%d'\n" % port
    for k in range(n):
        texte += f"[[pipeline]]\nid='r{k}'\n[[pipeline.input]]\nkind='tcp'\naddress='127.0.0.1:{6120+k}'\n"
    if n == 4:
        texte += ("[[pipeline]]\nid='voisine'\n[[pipeline.input]]\nkind='ntrip'\n"
                  "host='127.0.0.1'\nport=6140\nmountpoint='BANC'\n")
    cfg = rep / "station.toml"
    cfg.write_text(texte)
    route = "/api/vigie/restauration/"
    with service() as p:
        fichier = appel(route + "export", 200, '{"passwords":false}', brut=True)
        d = {"file_b64": base64.b64encode(fichier).decode()}
        d["apercu"] = appel(route + "apercu", 200, json.dumps(d))["apercu"]
        d["choix"] = {"envoyer": False}
        assert appel(route + "appliquer", 200, json.dumps(d))["ok"]
        assert p.wait(timeout=60) == 76
    avant = tomllib.loads(texte)["pipeline"]
    apres = tomllib.loads(cfg.read_text())["pipeline"]
    assert [r["id"] for r in apres] == [r["id"] for r in avant]
    with service() as p:
        date_evenement("Réglages téléchargés")
        date_evenement("Réglages restaurés")
        if n == 5:
            appel("/api/vigie/reset", 202, '{"confirm":true}')
            date_evenement("Réglages remis à zéro depuis la page")
            assert p.wait(timeout=60) == 76
    print(n, "récepteurs, sauvegarde relue et restaurée, dates du journal vérifiées", flush=True)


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
    with service() as p:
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
    assert p.returncode == 0
    anciennes(4)
    anciennes(5)

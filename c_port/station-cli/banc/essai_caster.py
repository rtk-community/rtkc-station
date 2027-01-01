#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Essai demandé depuis Réglages. Station et doublure locales, sans flux."""
import http.client
import json
import os
from pathlib import Path
import select
import shlex
import socket
import runpy
import subprocess
import sys
import tempfile
import time

_ports = runpy.run_path(os.path.join(os.path.dirname(__file__), "ports.py"))
port_libre = _ports["port_libre"]

LOCAL = "127.0.0.1"
ROUTE = "/api/setup/test-caster"
MOT = "ESSAI-FICTIF-ONLY"


def requete(port, chemin, donnees, cookie="", type_corps="application/json", relaye=False):
    c = http.client.HTTPConnection(LOCAL, port, timeout=20)
    entetes = {"Origin": f"http://{LOCAL}:{port}", "Content-Type": type_corps}
    if relaye:
        entetes["X-Forwarded-For"] = LOCAL
    if cookie:
        entetes["Cookie"] = cookie
    c.request("POST", chemin, donnees if isinstance(donnees, bytes) else json.dumps(donnees), entetes)
    return c


def reponse(c, attendu):
    try:
        r = c.getresponse()
        corps = r.read()
        assert r.status == attendu, (attendu, r.status, corps[:256])
        assert MOT.encode() not in corps
        if r.getheader("Content-Type", "").startswith("application/json"):
            return json.loads(corps), r.getheader("Set-Cookie", "").split(";")[0]
        return {}, ""
    finally:
        c.close()


def source(s, version):
    lien, pair = s.accept()
    assert pair[0] == LOCAL
    lien.settimeout(4)
    brut = b""
    while b"\r\n\r\n" not in brut:
        bloc = lien.recv(8192)
        assert bloc and len(brut) < 16384
        brut += bloc
    assert brut.endswith(b"\r\n\r\n")
    if version == 1:
        assert brut.startswith(f"SOURCE {MOT} / MP1 \r\n".encode())
    else:
        assert brut.startswith(b"POST / MP1  HTTP/1.1\r\n")
        assert b"Ntrip-Version: Ntrip/2.0\r\n" in brut
    return lien


def sans_flux(lien):
    try:
        assert not lien.recv(1), "correction inattendue"
    except ConnectionResetError:
        pass


def controles(racine, port):
    config = racine / "station.toml"
    mdp = racine / "secrets/ui-password"
    initial = (config.stat().st_mtime_ns, config.read_bytes())
    with socket.socket() as s:
        s.bind((LOCAL, port_libre()))
        s.listen(2)
        s.settimeout(5)
        donnees = dict(host=LOCAL, port=s.getsockname()[1], mountpoint=" MP1 ", password=MOT)
        # Le local direct est libre. Une requête relayée est distante,
        # même si le relais indique une adresse locale.
        reponse(requete(port, ROUTE, donnees, relaye=True), 401)
        assert not select.select([s], [], [], 0)[0]
        direct = requete(port, ROUTE, donnees)
        with source(s, 2) as lien:
            lien.sendall(b"HTTP/1.1 200 OK\r\n\r\n")
            assert reponse(direct, 200)[0]["ok"]
            sans_flux(lien)
        assert initial == (config.stat().st_mtime_ns, config.read_bytes())

        _, session = reponse(requete(port, "/api/login/setup", {"password": "exemple-local-temporaire"}), 200)
        assert session.startswith("rtkc_session=")
        reponse(requete(port, "/api/login/local", {"required": True}, session), 200)
        assert reponse(requete(port, ROUTE, donnees), 401)[0]["code"] == "login_required"
        secret = (mdp.stat().st_mtime_ns, mdp.read_bytes())
        reponse(requete(port, ROUTE, b"x", session, "text/plain"), 415)
        reponse(requete(port, ROUTE, b"{", session), 400)
        for corps in ([], {}, dict(donnees, port=65536), dict(donnees, tls=1), dict(donnees, version=256),
                      b'{"host":"127.0.0.1","host":"127.0.0.1","password":"p","mountpoint":"M","port":%d}' %
                      donnees["port"]):
            reponse(requete(port, ROUTE, corps, session), 422)
        assert not select.select([s], [], [], 0)[0], "connexion sans accord ou requête invalide"

        # Une seule tentative. La fermeture de la page doit la libérer
        # avant l'expiration du délai de 12 secondes.
        premier = requete(port, ROUTE, donnees, session)
        with source(s, 2) as lien:
            autre = requete(port, ROUTE, donnees, session)
            assert reponse(autre, 409)[0]["code"] == "caster_busy"
            assert not select.select([s], [], [], 0)[0]
            premier.close()
            sans_flux(lien)

        for statut, code in ((b"ICY 200 OK", "ok"), (b"ERROR - Bad Password", "auth_refused"),
                             (b"HTTP/1.1 401 Unauthorized", "auth_refused"),
                             (b"HTTP/1.1 404 Not Found", "not_found"),
                             (b"HTTP/1.1 409 Conflict", "conflict"), (b"", "network"),
                             (b"HTTP/1.1 200 OK", "ok")):
            for v in (1, 2):
                c = requete(port, ROUTE, dict(donnees, version=v, user="" if v == 1 else "u", tls=False), session)
                with source(s, v) as lien:
                    if statut:
                        lien.sendall(statut + b"\r\n\r\n")
                    else:
                        lien.shutdown(socket.SHUT_WR)
                    rep, _ = reponse(c, 200)
                    assert rep["ok"] == (code == "ok") and rep["code"] == code and rep["message"], rep
                    sans_flux(lien)

    # Le port local vient d'être fermé.
    rep, _ = reponse(requete(port, ROUTE, donnees, session), 200)
    assert not rep["ok"] and rep["code"] == "network"
    assert initial == (config.stat().st_mtime_ns, config.read_bytes())
    assert secret == (mdp.stat().st_mtime_ns, mdp.read_bytes())
    assert not list(racine.glob("station.toml.*"))
    assert not (racine / "reglages.jsonl").exists()
    assert not list((racine / "secrets").glob("caster*"))


def essai(dossier):
    port = port_libre()
    chemins = {k: v for k, v in os.environ.items() if not k.startswith(("STATION_", "RTKC_", "RUST_"))}
    vide = dossier / "vide"
    vide.mkdir()
    chemins.update(STATION_LISTEN=f"{LOCAL}:{port}", HOME=str(dossier), STATION_BASE_DIR=str(dossier),
                   STATION_DEV_DIR=str(vide), STATION_SYS_DIR=str(vide), STATION_SERIAL_BY_ID=str(vide),
                   STATION_SERIAL_BY_PATH=str(vide))
    with (dossier / "sortie").open("wb") as sortie:
        prefixe = sys.argv[2:] or shlex.split(os.environ.get("SCL_VALGRIND", ""))
        cmd = [*prefixe, str(Path(sys.argv[1]).resolve()), "-c", str(dossier / "station.toml")]
        with subprocess.Popen(cmd, cwd=dossier, env=chemins, stdout=sortie, stderr=subprocess.STDOUT) as p:
            try:
                fin = time.monotonic() + 60
                while p.poll() is None and time.monotonic() < fin:
                    try:
                        socket.create_connection((LOCAL, port), timeout=1).close()
                        break
                    except OSError:
                        time.sleep(0.05)
                else:
                    raise AssertionError("Station simulée indisponible")
                controles(dossier, port)
                assert p.poll() is None
            finally:
                if p.poll() is None:
                    p.terminate()
                try:
                    code = p.wait(timeout=30)
                except subprocess.TimeoutExpired:
                    p.kill()
                    raise
    assert code in (0, -15, 143), code
    assert MOT.encode() not in (dossier / "sortie").read_bytes()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temporaire:
        essai(Path(temporaire))
    print("Essai caster local, session, concurrence, abandon, réponses v1/v2 et réglages intacts.")

# SPDX-License-Identifier: AGPL-3.0-or-later
"""Un clic dans Chromium sur Station neuve, redémarrage effectif et pseudo-terminal privé."""
import contextlib
import os
from pathlib import Path
import runpy
import socket
import subprocess
import sys
import tempfile
import time
import tomllib

if {n for i, n in socket.if_nameindex()} != {"lo"}:
    sys.exit("Réseau isolé requis. Lancer make test-reglage-accueil.")
banc = runpy.run_path(str(Path(__file__).with_name("reglage_auto.py")))
programme = Path(sys.argv[1]).resolve(strict=True)
page = Path(__file__).resolve().parents[3] / "scripts/test-station-vigie-reglage.cjs"

with tempfile.TemporaryDirectory() as dossier, contextlib.ExitStack() as pile:
    base = Path(dossier) / "station"
    base.mkdir()
    cfg = base / "station.toml"
    rx = banc["Recepteur"]("f9p", "nmea")
    pile.callback(rx.fin)
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    env = dict(PATH=os.environ["PATH"], HOME=dossier, STATION_LISTEN=f"127.0.0.1:{port}",
               ST_HORLOGE_ETAT="synchro")
    banc["Banc"].ports_fictifs(env, str(base))
    env.update(STATION_BASE_DIR=str(base), STATION_SERIAL_PATH=str(base / "serie"))
    serie = Path(env["STATION_SERIAL_BY_ID"]) / "usb-u-blox_simule-if00"
    serie.symlink_to(rx.chemin)
    journal = pile.enter_context((base / "journal").open("wb"))

    def demarrer():
        p = subprocess.Popen([programme, "-c", cfg], cwd=base, env=env, stdout=journal, stderr=journal)
        pile.callback(lambda: banc["arreter"](p) if p.poll() is None else None)
        for _ in range(300):
            if p.poll() is not None:
                break
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=.5):
                    return p
            except ConnectionRefusedError:
                time.sleep(.1)
        raise AssertionError("Démarrage impossible")

    avant = demarrer()
    rx.silence()
    nav = subprocess.Popen(["node", str(page), str(port)])
    try:
        fin = time.monotonic() + 100
        while nav.poll() is None and avant.poll() is None and time.monotonic() < fin:
            rx.silence()
            time.sleep(.1)
        assert avant.poll() == 76, ("relance attendue", avant.poll(), nav.poll())
        rx.silence()
        chaine, = tomllib.loads(cfg.read_text(encoding="utf-8"))["pipeline"]
        assert chaine["id"] == "base" and "station" not in chaine
        assert chaine["input"][0]["device"] == str(serie) and chaine["input"][0]["baud"] == 115200
        assert chaine["output"][0]["kind"] == "rinex"
        contenu = cfg.read_bytes()
        print("Station neuve, ajout et sortie 76 sans commande", flush=True)
        apres = demarrer()
        assert nav.wait(timeout=175) == 0, (rx.trace, rx.erreur)
        rx.controler()
        assert rx.trace == ["VERSIONA", "lif", "MON-VER", "SEC-UNIQID", "lecture", "réglage", "mesures", "enregistrement"], rx.trace
        assert cfg.read_bytes() == contenu
        assert apres.poll() is None
        print("Un clic, une relance, un seul enregistrement après les mesures", flush=True)
    finally:
        if nav.poll() is None:
            nav.terminate()
            nav.wait(timeout=15)

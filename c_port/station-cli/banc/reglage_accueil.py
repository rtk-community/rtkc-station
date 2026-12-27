# SPDX-License-Identifier: AGPL-3.0-or-later
"""Un clic dans Chromium, redémarrages effectifs et pseudo-terminal privé.

Station neuve et récepteur à régler, Station neuve et récepteur qui envoie déjà ses mesures
à une autre vitesse, Station restaurée dont le récepteur a été remplacé."""
import contextlib
import os
from pathlib import Path
import runpy
import socket
import subprocess
import sys
import tempfile
import termios
import time
import tomllib

if {n for i, n in socket.if_nameindex()} != {"lo"}:
    sys.exit("Réseau isolé requis. Lancer make test-reglage-accueil.")
banc = runpy.run_path(str(Path(__file__).with_name("reglage_auto.py")))
programme = Path(sys.argv[1]).resolve(strict=True)
page = Path(__file__).resolve().parents[3] / "scripts/test-station-vigie-reglage.cjs"

RESTAUREE = """version = 1
[station]
name = "Restaurée"
[api]
listen = "127.0.0.1:{port}"
[[pipeline]]
id = "base"
[pipeline.station]
station_id = 42
llh = [45.1, 5.2, 210.5]
[[pipeline.input]]
kind = "serial"
device = "{ancien}"
baud = 115200
[[pipeline.output]]
kind = "rinex"
dir = "enregistrements/base"
"""
CHAINE = ("base", "serial", 115200)


def lire(cfg):
    return tomllib.loads(cfg.read_text(encoding="utf-8"))


def parcours(nom, modele, cas, etiquette):
    print(f"Parcours {nom}", flush=True)
    with tempfile.TemporaryDirectory() as dossier, contextlib.ExitStack() as pile:
        base = Path(dossier) / "station"
        base.mkdir()
        cfg = base / "station.toml"
        rx = banc["Recepteur"](modele, cas)
        pile.callback(rx.fin)
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        env = dict(PATH=os.environ["PATH"], HOME=dossier, STATION_LISTEN=f"127.0.0.1:{port}",
                   ST_HORLOGE_ETAT="synchro")
        banc["Banc"].ports_fictifs(env, str(base))
        env.update(STATION_BASE_DIR=str(base), STATION_SERIAL_PATH=str(base / "serie"))
        serie = Path(env["STATION_SERIAL_BY_ID"]) / etiquette
        serie.symlink_to(rx.chemin)
        if rx.vitesse:
            # Port d'un adaptateur neuf, à la vitesse par défaut de Linux.
            t = termios.tcgetattr(rx.maitre)
            t[4] = t[5] = termios.B9600
            termios.tcsetattr(rx.maitre, termios.TCSANOW, t)
        avant = None
        if nom == "restaurée":
            cfg.write_text(RESTAUREE.format(port=port, ancien=serie.with_name("usb-1a86_ancien-if00-port0")))
            cfg.chmod(0o600)
            avant = lire(cfg)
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

        service, relances = demarrer(), 0
        rx.silence()
        nav = subprocess.Popen(["node", str(page), str(port), nom])
        try:
            fin = time.monotonic() + 280
            while nav.poll() is None and time.monotonic() < fin:
                if cas != "nmea" or not relances:
                    rx.silence()
                if service.poll() is not None:
                    assert service.poll() == 76, ("relance attendue", service.poll())
                    rx.silence()
                    service, relances = demarrer(), relances + 1
                time.sleep(.1)
            assert nav.poll() == 0, (nom, nav.poll(), relances, rx.trace, rx.erreur)
            rx.controler()
            assert service.poll() is None
            apres = lire(cfg)
            chaine, = apres["pipeline"]
            entree, = chaine["input"]
            assert (chaine["id"], entree["kind"], entree["baud"]) == CHAINE and entree["device"] == str(serie), chaine
            if nom == "neuve":
                assert relances == 1 and "station" not in chaine
                assert chaine["output"][0]["kind"] == "rinex"
                assert rx.trace == ["VERSIONA", "lif", "MON-VER", "SEC-UNIQID", "lecture", "réglage", "mesures", "enregistrement"], rx.trace
                print("Un clic, une relance, un seul enregistrement après les mesures", flush=True)
                return
            # Aucune commande n'a été envoyée et la chaîne reçoit enfin les mesures.
            assert relances == 2, relances
            rx.silence()
            etat, = banc["requete"](port, "/api/status")[1]["pipelines"]
            assert etat["inputs"][0]["state"] == "receiving", etat["inputs"]
            assert etat["types"], etat
            if avant:
                avant["pipeline"][0]["input"][0]["device"] = str(serie)
                # Un champ écrit avec sa valeur par défaut n'est pas un réglage perdu.
                def garde(a, b):
                    if isinstance(a, dict):
                        return all(k in b and garde(v, b[k]) for k, v in a.items())
                    if isinstance(a, list):
                        return len(a) == len(b) and all(map(garde, a, b))
                    return a == b
                assert garde(avant, apres), (avant, apres)
            print("Un clic, vitesse trouvée et enregistrée, aucun octet envoyé au récepteur", flush=True)
        except BaseException:
            print((base / "journal").read_text(errors="replace")[-2000:], file=sys.stderr)
            raise
        finally:
            if nav.poll() is None:
                nav.terminate()
                nav.wait(timeout=15)


PARCOURS = {"neuve": ("f9p", "nmea", "usb-u-blox_simule-if00"),
            "vitesse": ("mosaic", "vitesse-mosaic", "usb-1a86_USB_Serial-if00-port0"),
            "restaurée": ("um980", "vitesse-um980", "usb-1a86_USB_Serial-if00-port0")}
for nom in sys.argv[2:] or PARCOURS:
    parcours(nom, *PARCOURS[nom])

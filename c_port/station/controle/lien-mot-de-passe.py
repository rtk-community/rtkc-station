# SPDX-License-Identifier: AGPL-3.0-or-later
"""Courriel « mot de passe oublié » : ses liens portent les adresses de la Station, quel que soit le nom par lequel
la page est ouverte. Faux serveur de courriel sur 127.0.0.1, même espace réseau privé et mêmes visiteurs que
gestes-proteges.py.
"""
from pathlib import Path
import quopri
import re
import runpy
import socketserver
import tempfile
import threading
import time

O = runpy.run_path(str(Path(__file__).resolve().parent / "gestes-proteges.py"))
appel, service, STATION, PORT, APPAREIL, MDP = (O[k] for k in ("appel", "service", "STATION", "PORT", "APPAREIL", "MDP"))
FIN = "/vigie/connexion.html#reinitialiser="
RECUS, DESTINATAIRES = [], []


class Courriel(socketserver.StreamRequestHandler):
    def handle(self):
        self.wfile.write(b"220 essai\r\n")
        for ligne in self.rfile:
            mot = ligne[:4].upper()
            if mot == b"DATA":
                self.wfile.write(b"354 suite\r\n")
                corps = b""
                while (ligne := self.rfile.readline()) not in (b".\r\n", b""):
                    corps += ligne
                RECUS.append(quopri.decodestring(corps.split(b"\r\n\r\n", 1)[1]).decode())
            elif mot == b"RCPT":
                DESTINATAIRES.append(ligne.decode())
            elif mot == b"QUIT":
                self.wfile.write(b"221 fin\r\n")
                return
            self.wfile.write(b"250 ok\r\n")


def demander(visiteur, **entetes):
    """Le courriel reçu après une demande de lien, alertes ordinaires écartées."""
    vus = len(RECUS)
    appel(visiteur, "/api/login/forgot", {}, code=200, **entetes)
    fin = time.monotonic() + 60
    while time.monotonic() < fin:
        for texte in RECUS[vus:]:
            if "reinitialiser=" in texte:
                return texte
        time.sleep(.05)
    raise AssertionError(("courriel non reçu", entetes, RECUS[vus:]))


def liens(texte, adresses):
    vus = re.findall(r"\S*reinitialiser=[0-9a-f]{48}", texte)
    jetons = {v[-48:] for v in vus}
    assert len(jetons) == 1, vus
    jeton = jetons.pop()
    assert vus == [a + FIN + jeton for a in adresses], (vus, adresses)
    assert set(re.findall(r"https?://[^\s/]+", texte)) == {a for a in adresses if a}, texte
    return jeton


def principal():
    O["reseau"]()
    socketserver.ThreadingTCPServer.allow_reuse_address = True
    faux = socketserver.ThreadingTCPServer(("127.0.0.1", 0), Courriel)
    faux.daemon_threads = True
    threading.Thread(target=faux.serve_forever, daemon=True).start()
    config = (f'version = 1\n[station]\nauto_receivers = true\n[api]\nlisten = "%s:{PORT}"\n[notify]\nemail_to = "a@example.invalid"\n'
              f'email_from = "de@example.invalid"\nemail_smtp = "smtp://127.0.0.1:{faux.server_address[1]}"\nmin_level = "critical"\n')
    ici = f"http://{STATION}:{PORT}"
    with tempfile.TemporaryDirectory() as temp:
        d = Path(temp)
        (d / "station.toml").write_text(config % "0.0.0.0")
        with service(d):
            appel(APPAREIL, "/api/login/setup", {"password": MDP}, code=200)
            for k, nom in enumerate((f"station.local:{PORT}", None, "station", f"127.0.0.1:{PORT}")):
                entetes = {"Host": nom} if nom else {}
                jeton = liens(demander(f"192.168.50.{80 + k}", **entetes), [ici, ""])
            # Le dernier lien reçu sert, une seule fois.
            neuf = {"token": jeton, "password": MDP + "-neuf"}
            appel(APPAREIL, "/api/login/reset", neuf, code=200)
            appel(APPAREIL, "/api/login/reset", neuf, code=400)
        print("écoute sur toutes les adresses : lien vers l'adresse de la Station", flush=True)
        with service(d, KUBERNETES_SERVICE_HOST="192.0.2.9"):
            liens(demander(APPAREIL), [""])
        print("en conteneur : seule la fin de l'adresse est donnée", flush=True)
        (d / "station.toml").write_text(config % STATION)
        with service(d):
            liens(demander(APPAREIL, Host="station.local"), [ici])
        print("écoute sur une adresse : lien vers cette adresse", flush=True)


if __name__ == "__main__":
    principal()

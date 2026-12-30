# SPDX-License-Identifier: AGPL-3.0-or-later
"""Mise à jour d'une vraie Station par son lanceur : gardée si la base diffuse comme avant ou si elle se
taisait déjà, sinon l'ancienne version revient. Récepteur et caster simulés sur 127.0.0.1 ; cinq minutes.
Usage (réseau isolé) : maj-confirmation.py <rtkc-station>"""
import hashlib
import importlib.util
import json
from pathlib import Path
import shutil
import signal
import sys
import tempfile
import threading
import time

ICI = Path(__file__).resolve().parent
LANCEUR = ICI.parents[2] / "deploy/station/station-launcher.sh"
spec = importlib.util.spec_from_file_location("base_muette", ICI / "base-muette.py")
B = importlib.util.module_from_spec(spec)
spec.loader.exec_module(B)
VERSION = "9.9.9-essai"


class Station(B.Station):
    """Une base en service, puis sa mise à jour : le même programme, posé comme le fait la page."""

    def arret(self):
        self.p.send_signal(signal.SIGTERM)
        assert self.p.wait(60) == 0, self.journal.read_text(errors="replace")[-3000:]

    def mettre_a_jour(self):
        self.arret()
        dossier = self.dir / "bin" / VERSION
        dossier.mkdir(parents=True)
        shutil.copy2(B.programme, dossier / "rtkc-station")
        (self.dir / "bin/current").symlink_to(VERSION)
        (self.dir / "bin/pending.json").write_text(json.dumps({
            "update_id": 0, "origin": "manual", "version": VERSION, "attempts": 0, "confirm_within_s": 300,
            "sha256": hashlib.sha256(B.programme.read_bytes()).hexdigest(),
            "applied_at_utc": time.strftime("%Y-%m-%dT%H:%M:%S+00:00", time.gmtime())}))
        self.demarrer()

    def demarrer(self):
        self.lancer(["bash", LANCEUR, B.programme], STATION_UPDATE_MAX_ATTEMPTS="1")
        B.attendre(lambda: self.etats() is not None, 90, "page ouverte après la mise à jour")

    def neuve(self):
        """La version mise à jour est-elle celle qui tourne ?"""
        return (self.dir / "bin" / VERSION / "rtkc-station").samefile(f"/proc/{self.p.pid}/exe")

    def confirmee(self, delai):
        B.attendre(lambda: not (self.dir / "bin/pending.json").exists(), delai, "mise à jour non confirmée")
        assert self.p.poll() is None and self.neuve(), self.journal.read_text(errors="replace")[-3000:]


def suite(s):
    s.mettre_a_jour()
    s.confirmee(120)
    return "la base diffuse comme avant : mise à jour gardée"


def devenue_muette(s):
    s.rx.mesures = False
    s.mettre_a_jour()
    assert s.neuve()
    fin = time.monotonic() + 400
    while s.p.poll() is None:
        assert (s.dir / "bin/pending.json").exists(), "confirmée alors que la base ne diffuse plus"
        assert time.monotonic() < fin, "pas de retour"
        time.sleep(1)
    assert s.p.returncode == 75, s.p.returncode
    s.demarrer()
    assert not s.neuve() and json.loads((s.dir / "bin/rollback.json").read_text())["version"] == VERSION
    s.rx.mesures = True
    B.attendre(lambda: s.etats()[1] == "connected", 60, "diffusion reprise")
    return "la base ne diffuse plus après la mise à jour : l'ancienne version est revenue et diffuse"


def deja_muette(s):
    s.rx.retirer()
    B.attendre(lambda: B.ENTREE in s.alertes(), 90, "base dite muette")
    s.mettre_a_jour()
    s.confirmee(300)
    return "la base se taisait déjà : mise à jour gardée"


if __name__ == "__main__":
    B.programme, B.prefixe = Path(sys.argv[1]).resolve(), []
    with tempfile.TemporaryDirectory() as B.travail:
        B.erreurs, B.Station = [], Station
        fils = [threading.Thread(target=B.jouer, args=(f,)) for f in (suite, devenue_muette, deja_muette)]
        for f in fils:
            f.start()
        for f in fils:
            f.join()
    if B.erreurs:
        sys.exit("\n".join(B.erreurs))

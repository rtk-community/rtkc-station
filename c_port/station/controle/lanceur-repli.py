# SPDX-License-Identifier: AGPL-3.0-or-later
"""Démarrage et reprise avec le seul programme installé. Réseau et montages isolés."""
import errno
import hashlib
import importlib.util
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import threading

ICI = Path(__file__).resolve().parent
LANCEUR = ICI.parents[2] / "deploy/station/station-launcher.sh"
spec = importlib.util.spec_from_file_location("base_muette", ICI / "base-muette.py")
B = importlib.util.module_from_spec(spec)
spec.loader.exec_module(B)
CLE = "maintenance-stockage"


def relever(dossier):
    return {p.name: (p.stat().st_mtime_ns, p.read_bytes() if p.is_file() else None)
            for p in dossier.iterdir()}


class Base(B.Station):
    montee = False
    plein = None

    def ouvrir_caster(self, port):
        self.caster = socket.create_server(("127.0.0.1", port))
        self.recu = threading.Event()

        def source(lien):
            with lien:
                try:
                    lien.settimeout(45)
                    requete = lien.recv(8192)
                    if not requete:
                        return
                    lien.sendall(b"ICY 200 OK\r\n\r\n" if requete.startswith(b"SOURCE") else b"HTTP/1.1 200 OK\r\n\r\n")
                    observations = B.trame(1077, 60)
                    recu = b""
                    while bloc := lien.recv(4096):
                        recu = recu[-len(observations):] + bloc
                        if observations in recu:
                            self.recu.set()
                except OSError:
                    return

        def recevoir():
            # Le test de disponibilité du port peut précéder la vraie source.
            while True:
                try:
                    lien, _ = self.caster.accept()
                except OSError:
                    return
                threading.Thread(target=source, args=(lien,), daemon=True).start()

        threading.Thread(target=recevoir, daemon=True).start()

    def lancer(self):
        self.journal = self.dir.with_suffix(".log")
        versions = self.dir / "bin"
        versions.mkdir()
        cas = self.dir.name
        if cas == "plein_sans_verrou":
            # Petit système de fichiers privé, dont tous les numéros de fichier seront pris.
            subprocess.run(["mount", "-t", "tmpfs", "-o", "size=96m,nr_inodes=32", "tmpfs", versions], check=True)
            self.plein = versions
        (versions / "history").mkdir()
        if cas != "plein_sans_verrou":
            (versions / ".update.lock").touch(mode=0o600)
        empreinte = hashlib.sha256(B.programme.read_bytes()).hexdigest()
        (versions / "installed.sha256").write_text("" if cas.startswith("empreinte") else empreinte + "\n")
        if cas in ("empreinte", "lecture_seule_version", "plein_sans_verrou"):
            # Une version posée par la Station est en service et confirmée.
            (versions / "9.9.9").mkdir()
            shutil.copy2(B.programme, versions / "9.9.9" / "rtkc-station")
            (versions / "current").symlink_to("9.9.9")
        if cas == "en_attente":
            (versions / "pending.json").write_text('{"update_id":22,')
        vide = self.dir / "simulation"
        vide.mkdir()
        if cas.startswith("lecture_seule"):
            # Montage privé créé uniquement par la cible d'essai.
            subprocess.run(["mount", "--bind", self.dir, self.dir], check=True)
            self.montee = True
            subprocess.run(["mount", "-o", "remount,bind,ro", self.dir], check=True)
            assert os.statvfs(self.dir).f_flag & os.ST_RDONLY
        if cas == "plein_sans_verrou":
            try:
                for i in range(64):
                    (versions / f"bourre{i}").touch()
                raise AssertionError("le petit disque ne se remplit pas")
            except OSError as e:
                assert e.errno == errno.ENOSPC, e
        self.avant = relever(versions)
        self.reglages = (self.dir / "station.toml").read_bytes()
        super().lancer(["bash", LANCEUR, B.programme],
                       **{"STATION_" + cle: str(vide) for cle in ("DEV_DIR", "SYS_DIR", "SERIAL_BY_ID", "SERIAL_BY_PATH")})


def essayer(cas, mots):
    s = Base.__new__(Base)
    try:
        s.__init__(cas)
        assert s.recu.wait(30), "aucune observation sur le caster simulé"
        alerte = B.attendre(lambda: s.alertes().get(CLE), 45, "alerte absente de la page")
        assert alerte["level"] == "critical" and mots in alerte["message"], alerte
        # Ce que les pages montrent : les constats des agents.
        constat = B.attendre(lambda: next((d for d in s.lire("agents")["diagnoses"] if d["class"] == "maj.suspendue"), None),
                             150, "constat absent des pages")
        assert constat["level"] == "critical" and mots in constat["cause"], constat
        attendu = s.dir / "bin/9.9.9/rtkc-station" if cas in ("lecture_seule_version", "plein_sans_verrou") else B.programme
        assert attendu.samefile(f"/proc/{s.p.pid}/exe"), os.readlink(f"/proc/{s.p.pid}/exe")
        s.terminer()
        assert s.avant == relever(s.dir / "bin")
        assert s.reglages == (s.dir / "station.toml").read_bytes()
        print(cas, "trame 1077 reçue, alerte critique, réglages et versions inchangés", flush=True)
    except Exception:
        if hasattr(s, "journal") and s.journal.is_file():
            print(s.journal.read_text(errors="replace")[-2000:], file=sys.stderr)
        raise
    finally:
        try:
            if hasattr(s, "p") and s.p.poll() is None:
                s.terminer()
        finally:
            if s.montee:
                subprocess.run(["umount", s.dir], check=True)
            if s.plein:
                subprocess.run(["umount", s.plein], check=True)
            s.fermer()


def reparer_empreinte():
    """Sans version posée, une empreinte illisible ne cache rien : elle est réécrite, sans alerte."""
    s = Base.__new__(Base)
    try:
        s.__init__("empreinte_sans_version")
        assert s.recu.wait(30), "aucune observation sur le caster simulé"
        B.attendre(lambda: (s.dir / "bin/installed.sha256").read_text().strip()
                   == hashlib.sha256(B.programme.read_bytes()).hexdigest(), 30, "empreinte non réécrite")
        assert B.programme.samefile(f"/proc/{s.p.pid}/exe")
        assert CLE not in s.alertes()
        assert not [d for d in s.lire("agents")["diagnoses"] if d["class"] == "maj.suspendue"]
        print("empreinte_sans_version empreinte réécrite, trame 1077 reçue, pas d'alerte", flush=True)
    finally:
        try:
            if hasattr(s, "p") and s.p.poll() is None:
                s.terminer()
        finally:
            s.fermer()


if __name__ == "__main__":
    B.programme, B.prefixe = Path(sys.argv[1]).resolve(), []
    with tempfile.TemporaryDirectory() as B.travail:
        for cas, mots in (("lecture_seule", "lecture seule"), ("lecture_seule_version", "lecture seule"),
                          ("empreinte", "empreinte"), ("en_attente", "incomplète"),
                          ("plein_sans_verrou", "écriture")):
            essayer(cas, mots)
        reparer_empreinte()

# SPDX-License-Identifier: AGPL-3.0-or-later
"""Station en service qui ne diffuse plus : l'alerte part par les canaux réglés et dure jusqu'à la reprise.
Récepteurs, caster et webhook simulés sur 127.0.0.1. Lancer par test-base-muette (réseau isolé)."""
import http.client
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import os
from pathlib import Path
import pty
import shlex
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import tty

ENTREE, SORTIE = "input:base", "output:base:0"


def trame(numero, taille, satellite=True):
    corps = bytearray([0xD3, 0, taille, numero >> 4, (numero & 15) << 4]) + bytes(taille - 2)
    if satellite and numero != 1005:
        # MSM : un satellite, un signal et leur cellule. GPS et GLONASS classiques : compteur à un.
        for bit in ((73, 137, 169) if numero == 1077 else (59,) if numero <= 1004 else (56,)):
            corps[3 + bit // 8] |= 128 >> (bit % 8)
    crc = 0
    for octet in corps:
        crc ^= octet << 16
        for _ in range(8):
            crc = (crc << 1) ^ (0x1864CFB if crc & 0x800000 else 0)
    return bytes(corps) + crc.to_bytes(3, "big")


class Recepteur:
    """Port série simulé : position et, si `mesures`, observations chaque seconde."""

    def __init__(self, chemin):
        self.numero, self.satellite = 1077, True
        self.chemin, self.mesures, self.maitre = chemin, True, None
        self.fini, self.verrou = threading.Event(), threading.Lock()
        self.fil = threading.Thread(target=self.boucle, daemon=True)
        self.brancher()
        self.fil.start()

    def brancher(self):
        with self.verrou:
            self.maitre, esclave = pty.openpty()
            tty.setraw(esclave)
            os.set_blocking(self.maitre, False)
            self.chemin.symlink_to(os.ttyname(esclave))
            os.close(esclave)

    def retirer(self):
        with self.verrou:
            self.chemin.unlink()
            os.close(self.maitre)
            self.maitre = None

    def boucle(self):
        while not self.fini.wait(1):
            with self.verrou:
                if self.maitre is not None:
                    try:
                        os.write(self.maitre, trame(1005, 19) + (trame(self.numero, 60, self.satellite) if self.mesures else b""))
                    except OSError:
                        pass  # port pas encore ouvert par la Station

    def fermer(self):
        self.fini.set()
        self.fil.join()
        if self.maitre is not None:
            os.close(self.maitre)


class Webhook(HTTPServer):
    def __init__(self):
        super().__init__(("127.0.0.1", 0), Reponse)
        self.recu = []
        threading.Thread(target=self.serve_forever, daemon=True).start()


class Reponse(BaseHTTPRequestHandler):
    def do_POST(self):
        avis = json.loads(self.rfile.read(int(self.headers["content-length"])))
        self.server.recu.append((avis["event"], avis["key"], avis["level"], avis["message"]))
        self.send_response(200)
        self.send_header("content-length", "0")
        self.end_headers()

    def log_message(self, *args):
        pass


def caster(ecoute, sources):
    """Accepte chaque source NTRIP et jette ce qu'elle envoie."""
    def source(c):
        with c:
            try:
                debut = c.recv(4096)
                c.sendall(b"ICY 200 OK\r\n\r\n" if debut.startswith(b"SOURCE") else b"HTTP/1.1 200 OK\r\n\r\n")
                while c.recv(4096):
                    pass
            except OSError:
                pass
    while True:
        try:
            c, _ = ecoute.accept()
        except OSError:
            return
        sources.append(c)
        threading.Thread(target=source, args=(c,), daemon=True).start()


class Station:
    def __init__(self, nom):
        self.dir = Path(travail) / nom
        self.dir.mkdir()
        self.rx = Recepteur(self.dir / "recepteur")
        self.webhook = Webhook()
        self.ouvrir_caster(0)
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]
        (self.dir / "station.toml").write_text(f"""version = 1
[station]
name = "Essai"
[api]
listen = "127.0.0.1:{self.port}"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "serial"
device = "{self.rx.chemin}"
baud = 115200
[[pipeline.output]]
kind = "ntrip"
host = "127.0.0.1"
port = {self.caster.getsockname()[1]}
mountpoint = "ESSAI"
password_env = "ESSAI_CASTER"
[notify]
webhook = "http://127.0.0.1:{self.webhook.server_port}/avis"
quiet_s = 0
""")
        self.journal = self.dir / "journal"
        self.lancer()
        attendre(lambda: self.etats()[1] == "connected", 60, "diffusion vers le caster")

    def lancer(self, commande=None, **env):
        """Par défaut, le programme donné en argument ; un autre essai peut en lancer un autre."""
        with self.journal.open("ab") as sortie:
            self.p = subprocess.Popen([*(commande or [*prefixe, programme]), "-c", self.dir / "station.toml"], cwd=self.dir,
                                      stdout=sortie, stderr=subprocess.STDOUT, start_new_session=True,
                                      env=dict(PATH=os.environ["PATH"], HOME=str(self.dir), ESSAI_CASTER="faux",
                                               STATION_BASE_DIR=str(self.dir), **env))
        attendre(lambda: self.etats() is not None, 90, "page ouverte")

    def lire(self, route):
        h = http.client.HTTPConnection("127.0.0.1", self.port, timeout=20)
        try:
            h.request("GET", "/api/" + route)
            r = h.getresponse()
            return json.loads(r.read()) if r.status == 200 else None
        except OSError:
            assert self.p.poll() is None, self.journal.read_text(errors="replace")[-3000:]
            return None
        finally:
            h.close()

    def ouvrir_caster(self, port):
        self.caster, self.sources = socket.create_server(("127.0.0.1", port)), []
        threading.Thread(target=caster, args=(self.caster, self.sources), daemon=True).start()

    def rompre(self):
        """Le caster ne répond plus : écoute fermée, liaisons coupées."""
        for f in (self.caster, *self.sources):
            try:
                f.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
        self.caster.close()

    def etats(self):
        r = self.lire("status")
        return r and (r["pipelines"][0]["inputs"][0]["state"], r["pipelines"][0]["outputs"][0]["state"])

    def alertes(self):
        return {a["key"]: a for a in self.lire("monitor")["alerts"]}

    def avis(self, cle):
        return [a[0] for a in self.webhook.recu if a[1] == cle]

    def terminer(self):
        if self.p.poll() is None:
            self.p.send_signal(signal.SIGTERM)
            try:
                self.p.wait(60)
            except subprocess.TimeoutExpired:
                os.killpg(self.p.pid, signal.SIGKILL)
                self.p.wait()
        assert self.p.returncode == 0, (self.p.returncode, self.journal.read_text(errors="replace")[-3000:])

    def arreter(self):
        try:
            self.terminer()
        finally:
            self.fermer()

    def fermer(self):
        self.caster.close()
        self.webhook.shutdown()
        self.webhook.server_close()
        self.rx.fermer()


def attendre(condition, delai, quoi):
    fin = time.monotonic() + delai
    while not (v := condition()):
        assert time.monotonic() < fin, quoi
        time.sleep(.3)
    return v


def ouverte(s, debut, delai=60):
    """Alerte critique ouverte et reçue par le webhook en moins d'une minute."""
    attendre(lambda: s.alertes().get(ENTREE, {}).get("level") == "critical", debut + delai - time.monotonic(),
             "alerte critique attendue en moins d'une minute")
    attendre(lambda: s.avis(ENTREE) == ["raised"], 20, "alerte non reçue")
    return time.monotonic() - debut


def reprise(s, avant):
    attendre(lambda: s.avis(ENTREE) == ["raised", "resolved"], 60, "reprise non annoncée")
    attendre(lambda: SORTIE not in s.alertes(), 60, "sortie toujours en alerte")
    assert ENTREE not in s.alertes() and avant <= {k for _, k, _, _ in s.webhook.recu}, s.webhook.recu


def recepteur_retire(s):
    debut = time.monotonic()
    s.rx.retirer()
    d = ouverte(s, debut)
    assert "débranché" in s.alertes()[ENTREE]["message"], s.alertes()
    time.sleep(15)
    assert s.avis(ENTREE) == ["raised"] and "resolved" not in s.avis(SORTIE), s.webhook.recu
    s.rx.brancher()
    reprise(s, {ENTREE})
    return f"récepteur retiré : alerte reçue en {d:.0f} s, résolue à son retour"


def sans_mesures(s):
    debut = time.monotonic()
    s.rx.mesures = False
    d = ouverte(s, debut)
    # Le caster accepte encore la source : la sortie se ferme et se rouvre sans rien envoyer.
    while time.monotonic() < debut + 100:
        assert ENTREE in s.alertes() and s.avis(ENTREE) == ["raised"], s.webhook.recu
        assert "resolved" not in s.avis(SORTIE), s.webhook.recu
        time.sleep(1)
    s.rx.mesures = True
    reprise(s, {ENTREE})
    return f"récepteur sans mesures : alerte reçue en {d:.0f} s, gardée jusqu'à la reprise"


def sans_satellite(s):
    """Les messages continuent, mais aucun satellite ne figure dans les mesures."""
    for numero in (1077, 1004, 1012):
        with s.rx.verrou:
            s.rx.numero, s.rx.satellite = numero, False
        attendre(lambda: ENTREE in s.alertes(), 90, f"{numero} vide non signalé")
        assert s.etats()[0] == "receiving", s.etats()
        s.rx.satellite = True
        attendre(lambda: ENTREE not in s.alertes(), 60, f"{numero} avec satellite ignoré")
    return "MSM, GPS et GLONASS sans satellite : alerte jusqu'au retour des mesures"


def relance_sans_recepteur(s):
    """Le récepteur ne revient pas après un redémarrage : la base était en service, l'alerte part."""
    s.terminer()
    s.rx.retirer()
    s.lancer()
    d = ouverte(s, time.monotonic())
    s.rx.brancher()
    reprise(s, {ENTREE})
    return f"récepteur absent au redémarrage : alerte reçue en {d:.0f} s, résolue à son retour"


def relance_sans_mesures(s):
    """Alertes déjà envoyées, puis redémarrage : un récepteur relié mais sans mesures ne prouve pas la reprise."""
    port = s.caster.getsockname()[1]
    s.rompre()
    attendre(lambda: s.avis(SORTIE) == ["raised"], 60, "alerte de la sortie")
    s.rx.mesures = False
    ouverte(s, time.monotonic())
    s.terminer()
    s.ouvrir_caster(port)  # le caster est revenu, mais rien ne lui est envoyé
    s.lancer()
    # Sans rien qui la confirme, une alerte d'avant le redémarrage est dite résolue au bout de trois minutes.
    fin = time.monotonic() + 210
    while time.monotonic() < fin:
        assert "resolved" not in s.avis(ENTREE) + s.avis(SORTIE), s.webhook.recu
        time.sleep(1)
    assert s.alertes().get(ENTREE, {}).get("level") == "critical", s.alertes()
    s.rx.mesures = True
    attendre(lambda: all(s.avis(k)[-1] == "resolved" for k in (ENTREE, SORTIE)), 240, "reprise non annoncée")
    return "redémarrage sans mesures : rien n'est dit résolu avant la reprise"


def diagnostic_garde(s):
    """Un diagnostic déjà envoyé sur la liaison au caster reste ouvert quand la base se tait ensuite."""
    s.rompre()
    cles = attendre(lambda: {a[1] for a in list(s.webhook.recu) if a[1].startswith("agents:")}, 240, "diagnostic attendu")
    s.rx.retirer()
    fin = time.monotonic() + 200
    while time.monotonic() < fin:
        assert all(s.avis(k) == ["raised"] for k in cles), s.webhook.recu
        time.sleep(1)
    return f"{', '.join(sorted(cles))} : gardé pendant l'absence du récepteur"


def jouer(scenario):
    try:
        s = Station(scenario.__name__)
        try:
            time.sleep(35)  # la surveillance n'annonce rien pendant ses trente premières secondes
            assert ENTREE not in s.alertes() and not s.avis(ENTREE), s.webhook.recu
            texte = scenario(s)
        finally:
            s.arreter()
        print(texte, flush=True)
    except BaseException as e:  # noqa: BLE001 (rendu au fil principal)
        erreurs.append(f"{scenario.__name__} : {e!r}")


if __name__ == "__main__":
    programme = Path(sys.argv[1]).resolve()
    prefixe = shlex.split(sys.argv[2]) if len(sys.argv) > 2 else []
    erreurs = []
    with tempfile.TemporaryDirectory() as travail:
        fils = [threading.Thread(target=jouer, args=(f,)) for f in (recepteur_retire, sans_mesures, sans_satellite, relance_sans_recepteur,
                                                                    relance_sans_mesures, diagnostic_garde)]
        for f in fils:
            f.start()
        for f in fils:
            f.join()
    if erreurs:
        sys.exit("\n".join(erreurs))

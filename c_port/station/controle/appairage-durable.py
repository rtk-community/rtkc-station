# SPDX-License-Identifier: AGPL-3.0-or-later
"""Station complète, récepteur TCP simulé et deux serveurs TLS sur la boucle locale."""
import base64
import contextlib
import hashlib
import http.client
import http.server
import json
import os
from pathlib import Path
import runpy
import secrets
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import tomllib

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey

IP = "127.0.0.1"
outils = runpy.run_path(str(Path(__file__).with_name("liaison-service.py")))
programme, simulation = (Path(f).resolve(strict=True) for f in sys.argv[1:3])


def attendre(condition, attente, limite=12):
    fin = time.monotonic() + limite
    while time.monotonic() < fin:
        if condition():
            return
        time.sleep(.08)
    raise AssertionError(attente)


def date(secondes):
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(time.time() + secondes))


class Banc:
    def __init__(self, d, pile, nom):
        self.d, self.nom = d, nom
        self.incidents = []
        self.temps = self.gets = self.ouvertures = self.revelations = self.annonces = self.refus_jeton = 0
        self.confirmations, self.pubs, self.ids = [], [], []
        self.etat = "pending"
        self.faute = ""
        self.annonce = "normale"
        self.attente = 0
        self.auth = False
        self.proc = None
        self.cookie = ""
        self.ancien = False
        self.fichier = d / "station.toml"
        self.livre = d / ".station-liaison.json"
        self.cle = d / ".station-ed25519"
        self.avance = d / "avance"
        self.env = dict(PATH=os.environ["PATH"], HOME=str(d), STATION_BASE_DIR=str(d),
                        ST_HORLOGE_ETAT="synchro", LD_PRELOAD=str(simulation),
                        ST_BANC_AVANCE=str(self.avance), SSL_CERT_FILE=str(d / "ac.pem"))
        for k in ("STATION_DEV_DIR", "STATION_SYS_DIR", "STATION_SERIAL_BY_ID", "STATION_SERIAL_BY_PATH"):
            (d / k).mkdir()
            self.env[k] = str(d / k)
        tls = outils["certificats"](d, nom)
        self.ca = (d / "ac.pem").read_text()
        self.fp = hashlib.sha256(ssl.PEM_cert_to_DER_cert(self.ca)).hexdigest()
        self.emp = ":".join(self.fp[j:j+2].upper() for j in range(0, 64, 2))
        self.jeton = "st1." + secrets.token_hex(6) + "." + secrets.token_hex(18)
        self.mot = secrets.token_hex(20)
        self.nonce = base64.b64encode(secrets.token_bytes(16)).decode()
        self.entree = pile.enter_context(socket.create_server((IP, 0)))
        self.sortie = pile.enter_context(socket.create_server((IP, 0)))

        def envoyer():
            while True:
                try:
                    sock, _ = self.entree.accept()
                except OSError:
                    return
                try:
                    with sock:
                        while True:
                            sock.sendall(outils["mesure"]())
                            time.sleep(.5)
                except OSError:
                    pass

        threading.Thread(target=envoyer, daemon=True).start()
        with socket.socket() as sock:
            sock.bind((IP, 0))
            self.port = sock.getsockname()[1]
        self.fichier.write_text(f'[station]\nname = "Banc"\n[api]\nlisten = "{IP}:{self.port}"\n'
                                f'[[pipeline]]\nid = "base"\n[[pipeline.input]]\nkind = "tcp"\n'
                                f'address = "{IP}:{self.entree.getsockname()[1]}"\n'
                                '[[pipeline.output]]\nkind = "file"\ndir = "archives"\n')
        banc = self

        class Route(http.server.BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_GET(self):
                try:
                    corps = self.rfile.read(int(self.headers.get("Content-Length", 0)))
                    statut, obj = banc.servir(self, corps)
                    if statut is None:
                        return
                    rep = json.dumps(obj).encode()
                    self.send_response(statut)
                    if banc.faute == "tronquee" and self.path.endswith("/confirm"):
                        self.send_header("Content-Length", str(len(rep) + 10))
                    else:
                        self.send_header("Content-Length", str(len(rep)))
                    self.send_header("Content-Type", "application/json")
                    if statut == 429:
                        self.send_header("Retry-After", "65")
                    self.end_headers()
                    self.wfile.write(rep)
                except (BrokenPipeError, ConnectionResetError):
                    pass
                except Exception as exc:
                    banc.incidents.append((self.path, type(exc).__name__, exc.__traceback__.tb_next.tb_lineno))
                    self.send_error(500)

            do_POST = do_GET

        def serveur():
            h = pile.enter_context(http.server.ThreadingHTTPServer((IP, 0), Route))
            h.socket = tls.wrap_socket(h.socket, server_side=True)
            threading.Thread(target=h.serve_forever, daemon=True).start()
            pile.callback(h.shutdown)
            return h

        self.hub = serveur()
        self.public = serveur()
        self.env["ST_BANC_ANNONCE_PORT"] = str(self.public.server_port)
        self.url = f"https://{nom}:{self.hub.server_port}"
        self.journal = pile.enter_context((d / "journal").open("ab"))
        pile.callback(self.arret)
        self.lancer()

    def servir(self, req, corps):
        if req.server is self.public:
            self.annonces += 1
            assert req.path == "/.well-known/rtkc-hub" and req.headers["Host"] == self.nom
            obj = dict(service="rtkc-hub", pairing_port=9999, pairing_url="https://autre.invalid:1")
            if self.annonce != "absente":
                obj["ca_fingerprint_sha256"] = {"normale": self.emp, "invalide": "AA:", "fausse": "12"*32}[self.annonce]
            return 200, obj
        assert req.headers["Host"] == self.url[8:]
        if req.path == "/api/v1/meta":
            return 200, {"api_version": "1.0", "hub_instance_id": "simulation"}
        if req.path.startswith("/api/v1/station/"):
            if self.auth:
                assert req.headers.get("Authorization") == "Bearer " + self.jeton
                self.refus_jeton += 1
                return 401, {"code": "unauthorized"}
            return 200, {}
        assert not req.headers.get("Authorization")
        obj = json.loads(corps) if corps else {}
        if req.path == "/api/v1/pairing":
            self.ouvertures += 1
            assert req.command == "POST" and obj["wait"] is True and obj["pipelines"] == ["base"]
            assert obj["mountpoints"] == ["BASE"] or self.auth
            self.pub = obj["station_pub"]
            self.pubs.append(self.pub)
            self.commit = obj["commit"]
            self.id = "pr1." + secrets.token_hex(6)
            self.ids.append(self.id)
            if self.attente:
                self.attente -= 1
                return 429, {"error": "too_many_requests"}
            return 201, dict(id=self.id, ca_pem=self.ca, hub_nonce=self.nonce,
                             ca_fingerprint_sha256="ab"*32 if self.faute == "empreinte" else self.emp,
                             expires_at=date(self.temps + (600 if self.ancien else 604800)),
                             reveal_before=date(self.temps + 120), poll_s=3)
        cle = Ed25519PublicKey.from_public_bytes(base64.b64decode(self.pub.split(":")[1]))
        t = req.headers["x-pairing-time"]
        assert abs(int(t) - time.time() - self.temps) < 10
        msg = f"rtkc-pairing-v1 {req.command} {req.path} {t} {hashlib.sha256(corps).hexdigest()}"
        cle.verify(base64.b64decode(req.headers["x-pairing-signature"]), msg.encode())
        chemin = "/api/v1/pairing/" + self.id
        if req.path == chemin + "/reveal":
            self.revelations += 1
            assert self.id and self.ca in self.livre.read_text().replace("\\n", "\n")
            nonce = obj["station_nonce"]
            assert self.commit == hashlib.sha256(base64.b64decode(nonce)).hexdigest()
            texte = f"rtkc-pairing-v1\n{self.fp}\n{self.pub}\n{nonce}\n{self.nonce}"
            bits = int.from_bytes(hashlib.sha256(texte.encode()).digest()[:5], "big")
            code = "".join("0123456789ABCDEFGHJKMNPQRSTVWXYZ"[(bits >> (j*5)) & 31] for j in range(7, -1, -1))
            self.code = code[:4] + "-" + code[4:]
            if self.faute == "retard":
                self.faute = ""
                return 409, {"error": "too_late"}
            return 200, dict(code=self.code, state=self.etat)
        if req.path == chemin + "/withdraw":
            return 200, dict(state="cancelled")
        if req.path == chemin + "/confirm":
            assert corps == b"{}"
            h = tomllib.loads(self.fichier.read_text())["hub"]
            h = h[0] if isinstance(h, list) else h
            assert (self.d / h["token_file"]).read_text().strip() == self.jeton
            assert h["url"] == self.url
            self.confirmations.append(self.id)
            if self.faute == "perte":
                return None, {}
            return 200, dict(state="done")
        assert req.path == chemin and req.command == "GET"
        self.gets += 1
        if self.faute == "limite":
            self.faute = ""
            return 429, {"code": "too_many_requests"}
        rep = dict(code=self.code, state=self.etat, reason="Refus du banc" if self.etat == "refused" else None)
        if self.etat == "accepted":
            base = dict(pipeline="base", mountpoint="BASE-2", token=self.jeton, source_user="banc", source_password=self.mot)
            rep["hub"] = dict(mountpoint=base["mountpoint"], token=self.jeton, bases=[base], ca_pem=self.ca,
                              update_signing_key="ed25519:" + base64.b64encode(secrets.token_bytes(32)).decode(),
                              caster_port=self.sortie.getsockname()[1])
        return 200, rep

    def avancer(self, secondes):
        self.temps += secondes
        tmp = self.d / "temps.tmp"
        tmp.write_text(str(self.temps))
        tmp.replace(self.avance)

    def arret(self):
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()
            try:
                assert self.proc.wait(15) in (0, 76)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
                raise

    def lancer(self):
        self.arret()
        self.proc = subprocess.Popen([programme, "--config", self.fichier], cwd=self.d, env=self.env,
                                     stdout=self.journal, stderr=subprocess.STDOUT)

        def pret():
            assert self.proc.poll() is None, "Station arrêtée"
            try:
                return self.api("status") is not None
            except OSError:
                return False
        attendre(pret, "Démarrage de la Station")
        if not self.cookie:
            mot = dict(password=secrets.token_urlsafe(16))
            self.api("login/setup", mot)
            assert self.api("login", mot)["logged_in"]

    def api(self, route, corps=None, statut=200):
        c = http.client.HTTPConnection(IP, self.port, timeout=20)
        headers = {"Content-Type": "application/json", "Origin": f"http://{IP}:{self.port}", "Cookie": self.cookie}
        try:
            c.request("GET" if corps is None else "POST", "/api/" + route,
                      None if corps is None else json.dumps(corps).encode(), headers)
            r = c.getresponse()
            cookie = r.getheader("Set-Cookie")
            if cookie:
                self.cookie = cookie.split(";")[0]
            donnees = r.read()
            assert r.status == statut, (route, r.status, statut)
            return json.loads(donnees) if donnees else {}
        finally:
            c.close()

    def debut(self, statut=200, **options):
        demande = {"url": self.url, "pipelines": ["base"], **options}
        return self.api("pairing/start", demande, statut)

    def suivre(self):
        return self.api("pairing/poll", {})

    def etape(self):
        return self.api("vigie/reglages")["pairing"]["flow"]

    def annuler(self):
        assert self.api("pairing/cancel", {})["state"] == "cancelled"

    def verifier(self):
        assert not self.incidents, self.incidents
        assert self.cle.stat().st_mode & 0o777 == self.livre.stat().st_mode & 0o777 == 0o600
        assert len(set(self.pubs)) <= 1
        for valeur in (self.cle.read_bytes(), self.jeton.encode(), self.mot.encode()):
            assert valeur not in self.livre.read_bytes() and valeur not in (self.d / "journal").read_bytes()


def attente(b):
    demande = b.debut()
    assert demande["state"] == "pending" and demande["verified"] and "code" not in demande
    assert b.annonces == b.ouvertures == b.revelations == 1
    assert b.suivre()["state"] == "pending" and b.gets == 0
    b.avancer(4)
    assert b.suivre()["state"] == "pending" and b.gets == 1
    b.avancer(288)
    time.sleep(1.25)
    assert b.gets == 1
    for nb in (2, 3, 4):
        b.avancer(305)
        attendre(lambda: b.gets == nb, "suivi hors page")
    b.lancer()
    attendre(lambda: b.revelations == 2, "reprise après plus de dix minutes")
    assert b.ids[0] != b.ids[1] and b.etape()["state"] == "pending"
    b.etat = "refused"
    b.avancer(305)
    attendre(lambda: b.etape()["state"] == "refused", "refus")
    n = b.gets
    b.lancer()
    b.avancer(3700)
    time.sleep(1.3)
    assert b.ouvertures == 2 and b.gets == n and b.etape()["state"] == "refused"


def autorite(b):
    b.annonce = "invalide"
    assert b.debut()["state"] == "error" and b.ouvertures == 0
    b.annuler()
    b.annonce = "fausse"
    assert b.debut()["state"] == "error" and b.revelations == 0
    b.annuler()
    b.annonce = "absente"
    b.faute = "empreinte"
    assert b.debut()["state"] == "error" and b.revelations == 0
    b.annuler()
    b.faute = ""
    assert b.debut()["verified"] is False
    b.annuler()
    b.lancer()
    nouveau = b.d / "deux"
    nouveau.mkdir()
    tls = outils["certificats"](nouveau, b.nom)
    b.hub.socket.context.load_cert_chain(nouveau / "hub.pem", nouveau / "hub.key")
    b.ca = (nouveau / "ac.pem").read_text()
    b.fp = hashlib.sha256(ssl.PEM_cert_to_DER_cert(b.ca)).hexdigest()
    b.emp = ":".join(b.fp[j:j+2].upper() for j in range(0, 64, 2))
    n = b.ouvertures
    assert b.debut()["state"] == "ca_changed" and b.ouvertures == n
    b.annuler()
    assert b.debut(reset_trust=True)["state"] == "pending" and b.ouvertures == n+1
    b.annuler()


def delais(b):
    b.attente = 1
    assert b.debut()["state"] == "waiting"
    b.lancer()
    b.avancer(45)
    time.sleep(1.3)
    assert b.suivre()["state"] == "waiting" and b.ouvertures == 1
    b.avancer(25)
    attendre(lambda: b.revelations == 1, "reprise après Retry-After")
    b.faute = "limite"
    b.avancer(4)
    assert b.suivre()["state"] == "waiting"
    b.avancer(55)
    assert b.suivre()["state"] == "waiting" and b.gets == 1
    b.avancer(15)
    attendre(lambda: b.gets == 2, "GET différé")
    b.annuler()
    b.faute = "retard"
    assert b.debut()["state"] == "waiting"
    b.avancer(4)
    attendre(lambda: b.revelations == 3, "réouverture après too_late")
    b.annuler()
    b.ancien = True
    assert b.debut()["code"] == b.code and not b.annonces
    b.avancer(605)
    assert b.suivre()["state"] == "expired"
    b.annuler()
    assert b.debut(url=f"{IP}:1")["state"] == "waiting"
    b.annuler()


def changements(b):
    assert b.debut()["state"] == "pending"
    cfg = b.fichier.read_text().replace('"Banc"', '"Autre"')
    b.fichier.write_text(cfg)
    b.etat = "accepted"
    b.avancer(4)
    assert b.suivre()["state"] == "error"
    assert not b.confirmations and b.fichier.read_text() == cfg
    b.annuler()
    b.cle.chmod(0o644)
    b.lancer()
    assert b.debut(statut=500)["code"] == "pairing_key"
    b.cle.chmod(0o600)


def confirmation(b):
    b.etat = "accepted"
    b.faute = "perte"
    assert b.debut()["state"] == "confirming"
    assert b.confirmations == [b.id]
    # Même situation durable que juste après le renommage du TOML, avant le premier accusé.
    b.proc.kill()
    b.proc.wait()
    b.faute = ""
    b.avancer(31)
    b.lancer()
    attendre(lambda: b.etape() is None, "confirmation rejouée")
    assert b.confirmations == [b.id, b.id] and b.ouvertures == 1
    assert b.debut(statut=409)["code"] == "replace_confirmation_required"
    h = b.api("vigie/reglages")["pairing"]["hubs"][0]
    assert (h["proposed"], h["mountpoint"], h["verified"]) == ("BASE", "BASE-2", True)
    b.etat = "pending"
    b.auth = True
    b.lancer()
    attendre(lambda: b.refus_jeton > 0 and b.revelations == 2, "renouvellement automatique après 401", 35)
    b.lancer()
    b.avancer(3500)
    time.sleep(2)
    assert b.ouvertures == 2
    b.avancer(110)
    attendre(lambda: b.ouvertures == 3, "nouvelle tentative espacée")


def tronquee(b):
    b.faute = "tronquee"
    b.etat = "accepted"
    assert b.debut()["state"] == "confirming"
    assert b.confirmations == [b.id]
    b.faute = ""
    b.avancer(31)
    attendre(lambda: len(b.confirmations) == 2, "accusé tronqué")
    assert b.confirmations == [b.id, b.id] and b.ouvertures == 1


def coupure(b):
    b.env["ST_BANC_COUPURE"] = "1"
    b.lancer()
    b.etat = "accepted"
    try:
        b.debut()
    except http.client.RemoteDisconnected:
        pass
    assert b.proc.wait(10) == 88 and not b.confirmations
    del b.env["ST_BANC_COUPURE"]
    b.lancer()
    attendre(lambda: b.etape() is None, "reprise de l’écriture déjà durable")
    assert b.confirmations == [b.id] and b.ouvertures == 1


def horloge(b):
    b.env["ST_HORLOGE_ETAT"] = "non"
    b.lancer()
    assert b.debut()["state"] == "waiting" and not b.ouvertures and not b.annonces
    b.env["ST_HORLOGE_ETAT"] = "synchro"
    b.avancer(5)
    b.lancer()
    attendre(lambda: b.revelations == 1, "horloge synchronisée")


if __name__ == "__main__":
    assert {nom for _, nom in socket.if_nameindex()} == {"lo"}, "Lancer make essai-appairage-durable"
    os.umask(0o077)
    erreurs = []
    for cas in (attente, autorite, delais, changements, confirmation, tronquee, coupure, horloge):
        if sys.argv[3:] and cas.__name__ not in sys.argv[3:]:
            continue
        with tempfile.TemporaryDirectory() as dossier, contextlib.ExitStack() as ressources:
            essai = Banc(Path(dossier), ressources, IP if cas in (delais, changements) else "hub.test")
            try:
                cas(essai)
                essai.verifier()
                print("OK", cas.__name__, flush=True)
            except Exception as exc:
                import traceback
                traceback.print_exc()
                print(cas.__name__, essai.incidents, flush=True)
                erreurs.append(cas.__name__)
    if erreurs:
        sys.exit("Échecs " + ", ".join(erreurs))

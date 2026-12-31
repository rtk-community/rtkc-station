# SPDX-License-Identifier: AGPL-3.0-or-later
"""Station complète, récepteur TCP simulé et deux serveurs TLS sur la boucle locale."""
import base64
import contextlib
import hashlib
import http.client
import http.server
import json
import os
import pty
import tty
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


def materiel(numero):
    # RTCM 1033 synthétique, modèle et numéro du récepteur.
    charge = ((1033 << 12) | 1).to_bytes(3, "big") + b"\x00\x00\x00\x05UM980\x00"
    charge += bytes([len(numero)]) + numero.encode("ascii")
    trame = b"\xd3" + len(charge).to_bytes(2, "big") + charge
    crc = 0
    for octet in trame:
        crc ^= octet << 16
        for _ in range(8):
            crc = (crc << 1) ^ (0x1864CFB if crc & 0x800000 else 0)
    return trame + crc.to_bytes(3, "big")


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
        self.numero = ""
        self.dernier = 0
        self.corps = []
        self.retraits = 0
        self.attente_hub = set()  # demandes que l'administrateur du hub peut encore accepter
        self.decoupe = ""
        self.chaine = ["base"]
        self.pile = pile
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
                            if self.numero and time.monotonic() - self.dernier >= 10:
                                sock.sendall(materiel(self.numero))
                                self.dernier = time.monotonic()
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
                    if banc.decoupe and self.path.endswith(banc.decoupe):
                        banc.decoupe = ""
                        self.send_header("Content-Length", str(len(rep)))
                        rep = rep[:len(rep)//2]
                    elif banc.faute == "tronquee" and self.path.endswith("/confirm"):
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
        if req.path == "/api/v1/reports":
            assert req.command == "POST" and req.headers.get("Authorization") == "Bearer " + self.jeton
            # Comme le vrai hub, un jeton refusé l'est aussi pour les rapports.
            return (401, {"code": "unauthorized"}) if self.auth else (200, {})
        if req.path.startswith("/api/v1/station/"):
            if self.auth:
                assert req.headers.get("Authorization") == "Bearer " + self.jeton
                self.refus_jeton += 1
                return 401, {"code": "unauthorized"}
            return 200, {}
        assert not req.headers.get("Authorization")
        if self.faute == "muet":
            return None, {}
        obj = json.loads(corps) if corps else {}
        if req.path == "/api/v1/pairing":
            self.ouvertures += 1
            self.corps.append(obj)
            assert req.command == "POST" and obj["wait"] is True and obj["pipelines"] == self.chaine
            # Après écriture, même sans accusé, le nom attribué a remplacé la proposition.
            suffixe = "-2" if self.confirmations else ""
            assert obj["mountpoints"] == [x.upper() + suffixe for x in self.chaine]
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
            if self.faute == "revelation_muette":
                return None, {}
            self.revelations += 1
            # Comme le vrai hub, la nouvelle demande remplace celle qui attendait avec la même clé.
            self.attente_hub = {self.id}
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
            if self.faute == "autre_demande":
                return 200, dict(code="0000-0000", state=self.etat)
            if self.faute == "illisible":
                return 200, dict(state=self.etat)
            return 200, dict(code=self.code, state=self.etat)
        if req.path.endswith("/withdraw"):
            cible = req.path.split("/")[-2]
            assert cible in self.ids
            self.retraits += 1
            if self.faute == "lent":
                time.sleep(8)
                return None, {}
            if self.faute.startswith("retrait:"):
                return 200, json.loads(self.faute[8:])
            if self.faute == "deja_accepte":
                return 409, {"error": "already_accepted"}
            if cible == self.id and self.etat in ("accepted", "done"):
                return 409, {"error": "already_accepted"}
            self.attente_hub.discard(cible)
            return 200, dict(state="cancelled")
        if req.path == chemin + "/confirm":
            assert corps == b"{}"
            h = tomllib.loads(self.fichier.read_text())["hub"]
            h = h[0] if isinstance(h, list) else h
            assert (self.d / h["token_file"]).read_text().strip() == self.jeton
            assert h["url"] == self.url
            self.confirmations.append(self.id)
            if self.faute == "inconnue":
                return 404, {"error": "not_found"}
            if self.faute == "echue":
                return 409, {"error": "bad_state"}
            if self.faute == "accord_perdu":
                return 409, {"error": "unavailable"}
            if self.faute == "perte":
                return None, {}
            return 200, dict(state="done")
        assert req.path == chemin and req.command == "GET"
        self.gets += 1
        if self.faute == "signature":
            return 401, {"error": "bad_signature"}
        if self.faute == "limite":
            self.faute = ""
            return 429, {"code": "too_many_requests"}
        if self.faute == "renommage":
            self.fichier.write_text(self.fichier.read_text().replace('"Banc"', '"Après"'))
        if self.faute == "echue":
            self.faute, self.etat = "", "pending"
            return 200, dict(code=self.code, state="expired", decided_at=date(self.temps - 3610))
        rep = dict(code="0000-0000" if self.faute == "autre_suivi" else self.code, state=self.etat, reason="Refus du banc" if self.etat == "refused" else None)
        if self.etat == "accepted":
            base = dict(pipeline="base", mountpoint="BASE-2", token=self.jeton, source_user="banc", source_password=self.mot)
            bases = [dict(base, pipeline=x, mountpoint=x.upper()+"-2") for x in self.chaine]
            rep["hub"] = dict(mountpoint=base["mountpoint"], token=self.jeton, bases=bases, ca_pem=self.ca,
                              update_signing_key="ed25519:" + base64.b64encode(secrets.token_bytes(32)).decode(),
                              caster_port=self.sortie.getsockname()[1])
        if self.etat == "expired":
            rep["decided_at"] = date(self.temps - 3610)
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

    def annuler_code(self):
        rep = self.api("pairing/cancel", {})
        assert rep["state"] == "cancelled", rep
        return rep["message_code"]

    def restes(self):
        livre = json.loads(self.livre.read_text())
        return [(x["id"], x["message_code"]) for x in livre.get("withdrawals", [])]

    def annuler(self):
        assert self.api("pairing/cancel", {})["state"] == "cancelled"

    def verifier(self):
        assert not self.incidents, self.incidents
        assert self.cle.stat().st_mode & 0o777 == self.livre.stat().st_mode & 0o777 == 0o600
        assert len(set(self.pubs)) <= 1
        for valeur in (self.cle.read_bytes(), self.jeton.encode(), self.mot.encode()):
            assert valeur not in self.livre.read_bytes() and valeur not in (self.d / "journal").read_bytes()


def port_absent(b, auxiliaire=False):
    b.arret()
    maitre, esclave = pty.openpty()
    b.pile.callback(os.close, maitre)
    b.pile.callback(os.close, esclave)
    tty.setraw(esclave)
    port = b.d / "port-usb"
    port.symlink_to(os.ttyname(esclave))
    cfg = b.fichier.read_text()
    complement = ('[[pipeline.input]]\nkind = "tcp"\nrole = "ephemeris"\n'
                  f'address = "{IP}:{b.entree.getsockname()[1]}"\n') if auxiliaire else ""
    b.fichier.write_text(cfg[:cfg.index('kind = "tcp"')] + f'kind = "serial"\ndevice = "{port}"\nbaud = 115200\n'
                         + complement + cfg[cfg.index("[[pipeline.output]]"):])
    b.lancer()
    assert b.debut()["state"] == "pending"
    b.arret()
    port.unlink()
    b.lancer()
    time.sleep(3)
    assert b.etape()["state"] == "waiting" and b.etape()["message_code"] == "receiver_absent"
    assert b.ouvertures == 1
    port.symlink_to(os.ttyname(esclave))
    attendre(lambda: b.revelations == 2, "reprise au retour du port série", 25)
    b.etat = "accepted"
    b.avancer(4)
    assert b.suivre()["state"] == "done" and len(b.confirmations) == 1


def port_auxiliaire(b):
    port_absent(b, True)


def avec_numero(b):
    b.numero = "BANC42"
    attendre(lambda: b.dernier, "premier 1033")
    time.sleep(.5)
    assert b.debut()["state"] == "pending"
    assert "BANC42" not in json.dumps(b.corps)
    assert b.api("vigie/reglages")["pairing"]["previews"][0]["receivers"] == ["UM980"]
    assert json.loads(b.livre.read_text())["request"]["hardware"]["base"]
    b.etat = "accepted"
    b.lancer()
    attendre(lambda: b.gets == 1, "accord avant la deuxième trame 1033")
    assert b.etape()["state"] == "waiting" and b.etape()["message_code"] == "serial_wait"
    assert not b.confirmations


def serie(b):
    avec_numero(b)
    attendre(lambda: b.confirmations, "même numéro reçu dix secondes après", 18)
    assert b.corps[0]["receivers"] == ["UM980"] and b.corps[0]["version"]
    assert b.gets == 2, "attendre le numéro localement entre les deux lectures de la remise"
    assert b.ouvertures == 2 and b.confirmations == [b.id]


def sans_numero(b):
    avec_numero(b)
    b.numero = ""
    b.avancer(110)
    assert b.suivre()["state"] == "waiting" and not b.confirmations
    b.avancer(80)
    attendre(lambda: b.confirmations, "délai de trois minutes dépassé")


def autre_numero(b):
    avec_numero(b)
    b.numero = "AUTRE"
    b.dernier = 0
    attendre(lambda: b.retraits and b.etape()["state"] == "error", "récepteur remplacé")
    assert b.etape()["message_code"] == "serial_changed" and not b.confirmations
    assert b.retraits == 1 and "token_file" not in b.fichier.read_text()


def renommage(b):
    assert b.debut()["state"] == "pending"
    b.arret()
    b.fichier.write_text(b.fichier.read_text().replace('"Banc"', '"Autre"'))
    b.lancer()
    time.sleep(2)
    assert b.revelations == 2 and b.corps[-1]["name"] == "Autre"
    b.etat = "accepted"
    b.avancer(4)
    assert b.suivre()["state"] == "done" and len(b.confirmations) == 1


def renommage_en_attente(b):
    assert b.debut()["state"] == "pending"
    b.fichier.write_text(b.fichier.read_text().replace('"Banc"', '"Autre"'))
    b.avancer(4)
    assert b.suivre()["message_code"] == "settings_changed"
    b.avancer(4)
    attendre(lambda: b.revelations == 2, "réouverture avec les nouveaux réglages")
    assert b.corps[-1]["name"] == "Autre"
    b.etat = "accepted"
    b.avancer(4)
    assert b.suivre()["state"] == "done" and 'Autre' in b.fichier.read_text()


def chaine_supprimee(b):
    assert b.debut()["state"] == "pending"
    b.arret()
    b.fichier.write_text(b.fichier.read_text().replace('id = "base"', 'id = "autre"'))
    b.lancer()
    attendre(lambda: b.retraits == 1, "retrait de la demande sans chaîne")
    assert b.etape()["message_code"] == "receiver_missing"
    assert b.ouvertures == 1 and not b.confirmations


def refus_apres_401(b):
    b.etat = "accepted"
    assert b.debut()["state"] == "done" and b.proc.wait(8) == 76
    b.auth, b.etat = True, "pending"
    b.lancer()
    attendre(lambda: b.revelations == 2, "nouvelle demande après révocation", 35)
    assert b.refus_jeton > 0 and b.etape()["automatic"]
    b.etat = "refused"
    b.avancer(5)
    assert b.suivre()["state"] == "refused"
    b.lancer()
    b.avancer(3700)
    time.sleep(2)
    assert b.etape()["state"] == "refused" and b.ouvertures == 2
    b.annuler()
    assert json.loads(b.livre.read_text())["links"]["base"]["halt"] is True
    b.avancer(3700)
    time.sleep(2)
    assert b.etape() is None and b.ouvertures == 2


def pendant_accord(b):
    assert b.debut()["state"] == "pending"
    b.etat, b.faute = "accepted", "renommage"
    b.avancer(4)
    assert b.suivre()["state"] == "error"
    assert not b.confirmations and '"Après"' in b.fichier.read_text()
    assert b.retraits == 1


def decoupees(b):
    for suffixe in ("/pairing", "/reveal", "suivi"):
        if suffixe != "suivi":
            b.decoupe = suffixe
            rep = b.debut()
        else:
            assert b.debut()["state"] == "pending"
            b.decoupe = b.id
            b.avancer(4)
            rep = b.suivre()
        assert rep["state"] == "waiting" and rep["message_code"] == "interrupted", suffixe
        b.avancer(35)
        attendre(lambda: b.etape()["state"] == "pending", suffixe)
        b.annuler()


def remise_expiree(b):
    assert b.debut()["state"] == "pending"
    b.etat = "expired"
    b.avancer(3700)
    attendre(lambda: b.etape()["state"] != "pending", "échéance de remise")
    assert b.etape()["state"] == "waiting"
    b.etat = "pending"
    b.avancer(4)
    attendre(lambda: b.revelations == 2, "réouverture unique après expiration de la remise")
    b.etat = "expired"
    b.avancer(3700)
    attendre(lambda: b.etape()["state"] == "expired", "pas de boucle de réouverture")
    b.avancer(5000)
    time.sleep(1.2)
    assert b.ouvertures == 2


def confirmation_expiree(b):
    b.etat, b.faute = "accepted", "perte"
    assert b.debut()["state"] == "confirming"
    b.arret()
    b.faute = "echue"
    b.avancer(31)
    b.lancer()
    attendre(lambda: b.revelations == 2, "réouverture après une confirmation trop tardive", 20)
    # Le hub a reçu la demande, pas forcément la Station sa réponse : avancer l'heure trop tôt
    # repousserait la prochaine relecture de cinq minutes.
    attendre(lambda: b.etape()["state"] == "pending", "nouvelle demande prise en compte", 20)
    b.etat = "accepted"
    b.avancer(305)
    attendre(lambda: len(b.confirmations) == 3, "nouvelle confirmation", 20)
    assert b.ouvertures == 2 and b.pubs[0] == b.pubs[1]


def sortie_en_conflit(b):
    """Une sortie d'un autre récepteur occupe déjà la place : arrêt clair, base jamais coupée."""
    b.arret()
    config = b.fichier.read_text()
    autre = config[config.index("[[pipeline]]"):].replace('"base"', '"mat"').replace("archives", "archives2")
    b.fichier.write_text(config + autre + '[[pipeline.output]]\nkind = "ntrip"\nhost = "hub.test"\n'
                         f'port = {b.sortie.getsockname()[1]}\nmountpoint = "BASE-2"\nuser = "tiers"\n'
                         'password_file = "secrets/tiers"\nenabled = false\n')
    b.lancer()
    avant = b.fichier.read_text()
    b.etat = "accepted"
    rep = b.debut()
    assert (rep["state"], rep["message_code"], rep["saved"]) == ("error", "output_conflict", False), rep
    b.avancer(120)
    time.sleep(2)
    assert b.fichier.read_text() == avant and not b.confirmations and b.ouvertures == 1


def attente_longue(b):
    """Récepteur débranché plus de sept jours : la demande est présentée de nouveau, jamais abandonnée."""
    assert b.debut()["state"] == "pending"
    for nb in range(1, 9):
        b.avancer(86400)
        time.sleep(1.3)
    b.avancer(8 * 86400)
    attendre(lambda: b.revelations == 2, "nouvelle présentation après sept jours", 20)
    assert b.etape()["state"] == "pending" and b.pubs[0] == b.pubs[1]


def refus_confirmation(b):
    b.etat, b.faute = "accepted", "accord_perdu"
    rep = b.debut()
    assert rep["saved"] and rep["state"] == "error"
    assert b.proc.wait(8) == 76
    b.lancer()
    assert b.etape()["message_code"] == "confirmation_failed"
    assert b.api("settings")["pipelines"][0]["hub_link"]
    b.annuler()
    assert b.etape() is None


def stockage_interrompu(b):
    assert b.debut()["state"] == "pending"
    b.etat = "accepted"
    secrets = b.d / "secrets"
    garde = b.d / "garde"
    if secrets.exists():
        secrets.rename(garde)
    secrets.write_text("bloqué")
    b.avancer(4)
    rep = b.suivre()
    assert rep["state"] == "waiting" and rep["message_code"] == "storage"
    assert not b.confirmations and "token_file" not in b.fichier.read_text()
    secrets.unlink()
    if garde.exists():
        garde.rename(secrets)
    b.avancer(35)
    attendre(lambda: b.confirmations == [b.id], "reprise de l’écriture")
    assert b.ouvertures == 1 and b.proc.wait(8) == 76


def confirmation_inconnue(b):
    assert b.debut()["state"] == "pending"
    b.etat, b.faute = "accepted", "inconnue"
    b.avancer(305)
    assert b.proc.wait(10) == 76
    requete = json.loads(b.livre.read_text())["request"]
    assert not requete["stopped"] and not requete["id"]
    b.etat, b.faute = "pending", ""
    b.lancer()
    attendre(lambda: b.revelations == 2, "réouverture après identifiant de confirmation inconnu")
    assert len(b.confirmations) == 1 and b.etape()["state"] == "pending"
    assert b.pubs[0] == b.pubs[1] and b.corps[1]["mountpoints"] == ["BASE-2"]
    b.etat = "accepted"
    b.avancer(4)
    assert b.suivre()["state"] == "done" and b.confirmations == b.ids


def cle_indisponible(b):
    assert b.debut()["state"] == "pending"
    b.arret()
    b.cle.chmod(0o644)
    b.lancer()
    assert b.etape()["message_code"] == "key_invalid"
    assert b.ouvertures == 1
    b.annuler()
    b.cle.chmod(0o600)
    assert b.debut()["state"] == "pending" and b.revelations == 2
    b.arret()
    b.cle.rename(b.d / "absente")
    b.lancer()
    assert b.etape()["message_code"] == "key_invalid" and not b.cle.exists()
    b.annuler()
    (b.d / "absente").rename(b.cle)
    assert b.debut()["state"] == "pending" and b.revelations == 3


def groupe(b):
    b.arret()
    b.chaine.append("mat")
    config = b.fichier.read_text()
    b.fichier.write_text(config + config[config.index("[[pipeline]]"):].replace('"base"', '"mat"').replace("archives", "archives2"))
    b.lancer()
    b.etat = "accepted"
    assert b.debut(pipelines=b.chaine)["state"] == "done"
    assert b.proc.wait(8) == 76
    b.auth = True
    b.lancer()
    attendre(lambda: b.refus_jeton >= 2, "deux accès refusés", 35)
    attendre(lambda: len(b.confirmations) == 2, "réparation groupée", 20)
    assert b.ouvertures == 2 and b.corps[1]["pipelines"] == b.chaine
    assert b.proc.wait(8) == 76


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
    b.attente = 1
    assert b.debut(reset_trust=True)["state"] == "waiting" and b.ouvertures == n+1
    b.lancer()
    b.avancer(66)
    attendre(lambda: b.etape()["state"] == "pending", "réinitialisation conservée")
    assert b.ouvertures == n+2
    assert not json.loads(b.livre.read_text())["request"]["reset_trust"]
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


def reglage_illisible(b):
    assert b.debut()["state"] == "pending"
    cfg = b.fichier.read_text()
    b.fichier.write_text("en cours [")
    b.avancer(4)
    rep = b.suivre()
    assert rep["state"] == "waiting" and rep["message_code"] == "settings_unreadable"
    b.fichier.write_text(cfg)
    b.avancer(305)
    attendre(lambda: b.etape()["state"] == "pending", "retour des réglages")
    assert b.ouvertures == 1
    b.annuler()


def confirmation_horloge(b):
    b.etat, b.faute = "accepted", "perte"
    assert b.debut()["state"] == "confirming"
    b.arret()
    b.faute = ""
    b.env["ST_HORLOGE_ETAT"] = "non"
    b.avancer(31)
    b.lancer()
    attendre(lambda: b.etape()["message_code"] == "clock", "réglages écrits, confirmation en attente de l’heure")
    rep = b.etape()
    assert rep["state"] == "confirming" and rep["saved"]
    assert b.api("pairing/cancel", {}, 409)["code"] == "already_saved"
    b.env["ST_HORLOGE_ETAT"] = "synchro"
    b.lancer()
    attendre(lambda: b.etape() is None, "confirmation après synchronisation")
    assert b.confirmations == [b.id, b.id] and b.ouvertures == 1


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


def messages_reponse(b):
    """Une réponse pour une autre demande et une réponse illisible n'ont pas le même message."""
    b.faute = "autre_demande"
    rep = b.debut()
    assert (rep["state"], rep["message_code"]) == ("error", "identity"), rep
    b.annuler()
    b.faute = "illisible"
    rep = b.debut()
    assert (rep["state"], rep["message_code"]) == ("error", "bad_reply"), rep
    b.annuler()
    b.faute = ""
    assert b.debut()["state"] == "pending"
    b.etat, b.faute = "accepted", "autre_suivi"
    b.avancer(4)
    rep = b.suivre()
    assert (rep["state"], rep["message_code"]) == ("error", "identity"), rep
    assert not b.confirmations


def abandon(b):
    """Après un arrêt, l'abandon retire la demande du hub, ou dit qu'elle y reste."""
    def arretee(faute="illisible"):
        b.faute = faute
        assert b.debut()["state"] == "error"
        b.faute = ""
        return b.retraits

    def remplacee():
        """Une nouvelle demande sur le même hub prend la place de celles qui y restaient."""
        b.faute = ""
        assert b.debut()["state"] == "pending"
        assert b.annuler_code() == "cancelled" and b.restes() == [] and not b.attente_hub

    def oubliee(code, retraits, limite=2):
        debut = time.monotonic()
        rep = b.api("pairing/cancel", {})
        assert time.monotonic() - debut < limite, "réponse trop lente"
        assert (rep["state"], rep["message_code"]) == ("cancelled", code), rep
        assert b.retraits == retraits and b.etape() is None
        assert json.loads(b.livre.read_text())["request"] is None
        gets = b.gets
        time.sleep(1.2)
        assert b.gets == gets and not b.confirmations

    n = arretee()
    oubliee("cancelled", n + 1)
    # Même retrait après un redémarrage de la Station.
    n = arretee()
    b.lancer()
    oubliee("cancelled", n + 1)
    n = arretee()
    b.faute = "lent"
    oubliee("not_withdrawn", n + 1, 7)
    remplacee()
    n = arretee()
    b.faute = "deja_accepte"
    oubliee("already_accepted", n + 1)
    remplacee()
    # Identité à vérifier : aucun échange, mais l'utilisateur est prévenu.
    n = arretee("autre_demande")
    oubliee("not_withdrawn", n)
    b.avancer(4000)
    time.sleep(1.5)
    assert b.retraits == n and len(b.restes()) == 1
    remplacee()
    # Clé illisible : retrait impossible à signer.
    b.faute = ""
    assert b.debut()["state"] == "pending"
    b.arret()
    b.cle.chmod(0o644)
    b.lancer()
    n = b.retraits
    oubliee("not_withdrawn", n)
    b.cle.chmod(0o600)
    b.avancer(3700)
    attendre(lambda: not b.restes(), "retrait repris avec la clé de nouveau lisible")
    assert b.retraits == n + 1 and not b.attente_hub
    n = b.retraits
    # Demande déjà refusée : plus rien à retirer.
    assert b.debut()["state"] == "pending"
    b.etat = "refused"
    b.avancer(4)
    assert b.suivre()["state"] == "refused"
    oubliee("cancelled", n)
    # Réglages changés pendant l'accord : le hub, qui a accepté, garde la demande.
    b.etat = "pending"
    assert b.debut()["state"] == "pending"
    b.etat, b.faute = "accepted", "renommage"
    b.avancer(4)
    assert b.suivre()["message_code"] == "settings_conflict"
    b.faute = ""
    assert b.retraits == n + 1
    oubliee("already_accepted", n + 2)
    # Hub qui demande de patienter : le délai est respecté.
    b.etat = "pending"
    assert b.debut()["state"] == "pending"
    b.faute = "limite"
    b.avancer(4)
    assert b.suivre()["message_code"] == "rate_limit"
    oubliee("not_withdrawn", n + 2)


def abandon_hub_muet(b):
    """Le hub ne répond plus pendant une reprise : rien n'est annoncé annulé sans sa réponse,
    et la Station reprend le retrait jusqu'à cette réponse."""
    def reprise_muette():
        b.faute, b.etat = "", "pending"
        assert b.debut()["state"] == "pending"
        ancienne = b.id
        assert b.attente_hub == {ancienne}
        b.arret()
        b.faute = "muet"
        b.lancer()
        attendre(lambda: b.etape()["message_code"] == "retry", "hub sans réponse")
        return ancienne

    ancienne = reprise_muette()
    # Ce hub a déjà répondu à cette adresse : le message ne met pas le port en cause.
    assert "port" not in b.etape()["message"]
    assert b.annuler_code() == "not_withdrawn"
    assert b.etape() is None and b.attente_hub == {ancienne}
    assert b.restes() == [(ancienne, "not_withdrawn")]
    vues = b.api("vigie/reglages")["pairing"]["withdrawals"]
    assert vues == [{"url": b.url, "message_code": "not_withdrawn"}], vues
    # Une autre page qui abandonne à son tour reçoit la même réponse.
    assert b.annuler_code() == "not_withdrawn"
    # Le retrait reste dû après un redémarrage, puis se fait au retour du hub.
    b.lancer()
    b.avancer(400)
    time.sleep(1.5)
    assert b.restes() == [(ancienne, "not_withdrawn")] and b.attente_hub == {ancienne}
    b.faute = ""
    b.avancer(400)
    attendre(lambda: not b.restes(), "retrait au retour du hub")
    assert not b.attente_hub and b.retraits == 1 and b.etape() is None
    assert "withdrawals" not in b.api("vigie/reglages")["pairing"]
    # Demande acceptée entre-temps par l'administrateur : le dire, sans insister.
    ancienne = reprise_muette()
    assert b.annuler_code() == "not_withdrawn"
    b.faute, b.etat = "", "accepted"
    b.avancer(400)
    attendre(lambda: b.restes() == [(ancienne, "already_accepted")], "accord antérieur signalé")
    n = b.retraits
    b.avancer(4000)
    time.sleep(1.5)
    assert b.retraits == n and not b.confirmations
    b.avancer(86400)
    attendre(lambda: not b.restes(), "fin du rappel")
    # Passé sept jours, la demande n'existe plus sur le hub.
    ancienne = reprise_muette()
    assert b.annuler_code() == "not_withdrawn"
    b.avancer(7 * 86400 + 60)
    attendre(lambda: not b.restes(), "demande échue")
    # Une nouvelle demande acceptée par le hub remplace l'ancienne.
    ancienne = reprise_muette()
    b.faute = ""
    b.avancer(35)
    attendre(lambda: b.etape()["state"] == "pending", "reprise au retour du hub")
    assert b.id != ancienne and b.restes() == [] and b.attente_hub == {b.id}
    n = b.retraits
    assert b.annuler_code() == "cancelled" and not b.attente_hub and b.retraits == n + 1


def abandon_apres_ouverture(b):
    """Demande rouverte mais pas encore présentée : l'ancienne attend toujours, les deux sont retirées."""
    assert b.debut()["state"] == "pending"
    ancienne = b.id
    b.arret()
    b.faute = "revelation_muette"
    b.lancer()
    attendre(lambda: b.ouvertures == 2 and b.etape()["message_code"] == "retry", "présentation sans réponse")
    assert b.attente_hub == {ancienne}
    b.avancer(35)
    assert b.annuler_code() in ("cancelled", "not_withdrawn")
    b.faute = ""
    b.avancer(400)
    attendre(lambda: not b.restes(), "les deux demandes retirées")
    assert not b.attente_hub and b.retraits >= 2
    # Réglages modifiés pendant l'attente, puis hub sans réponse.
    assert b.debut()["state"] == "pending"
    ancienne = b.id
    b.fichier.write_text(b.fichier.read_text().replace('"Banc"', '"Autre"'))
    b.avancer(4)
    assert b.suivre()["message_code"] == "settings_changed"
    b.faute = "muet"
    b.avancer(4)
    attendre(lambda: b.etape()["message_code"] == "retry", "hub sans réponse")
    assert b.annuler_code() == "not_withdrawn"
    assert b.attente_hub == {ancienne} and b.restes() == [(ancienne, "not_withdrawn")]


def abandon_apres_accord(b):
    """Accord donné juste avant le clic : la liaison se termine et la réponse le dit."""
    assert b.debut()["state"] == "pending"
    b.etat = "accepted"
    rep = b.api("pairing/cancel", {})
    assert (rep["state"], rep["message_code"]) == ("pending", "accepted_first"), rep
    b.avancer(4)
    attendre(lambda: b.confirmations, "liaison terminée")
    assert b.proc.wait(8) == 76


def retrait_non_confirme(b):
    """Une réponse 200 qui ne dit pas que la demande est close ne vaut pas retrait."""
    for reponse in ('{}', '{"state": "pending"}', '{"error": "internal"}'):
        assert b.debut()["state"] == "pending"
        b.faute = "retrait:" + reponse
        assert b.annuler_code() == "not_withdrawn", reponse
        assert (b.id, "not_withdrawn") in b.restes(), (reponse, b.restes())
        b.faute = ""
        b.avancer(4000)
        attendre(lambda: not b.restes(), "demande retirée au nouvel essai")


def abandon_puis_reglages(b):
    """Accord donné avant le clic, puis réglages modifiés : la page dit l'arrêt."""
    assert b.debut()["state"] == "pending"
    b.etat = "accepted"
    assert b.api("pairing/cancel", {})["message_code"] == "accepted_first"
    b.fichier.write_text(b.fichier.read_text().replace('"Banc"', '"Autre"'))
    b.avancer(4)
    attendre(lambda: b.etape()["message_code"] == "settings_conflict", "arrêt dit sur la page")
    assert not b.confirmations


def port_des_stations(b):
    """Adresse d'un service sans HTTPS ou sans réponse : le message parle aussi du port."""
    class Page(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

    page = b.pile.enter_context(http.server.ThreadingHTTPServer((IP, 0), Page))
    threading.Thread(target=page.serve_forever, daemon=True).start()
    b.pile.callback(page.shutdown)
    for port in (page.server_port, 1):
        rep = b.debut(url=f"{IP}:{port}")
        assert (rep["state"], rep["message_code"]) == ("waiting", "unreachable"), rep
        assert "Hub injoignable" in rep["message"] and "port HTTPS des Stations" in rep["message"], rep
        b.annuler()
    # Une panne après l'accord ne met pas l'adresse en cause.
    b.etat, b.faute = "accepted", "perte"
    rep = b.debut()
    assert (rep["state"], rep["message_code"]) == ("confirming", "retry"), rep


def horloge(b):
    b.avancer(7200)
    b.env["ST_HORLOGE_ETAT"] = "non"
    b.lancer()
    assert b.debut()["state"] == "waiting" and not b.ouvertures and not b.annonces
    assert json.loads(b.livre.read_text())["request"]["blocked"] == 0
    inode = b.livre.stat().st_ino
    time.sleep(4)
    assert b.livre.stat().st_ino == inode
    b.env["ST_HORLOGE_ETAT"] = "synchro"
    b.avancer(-7200)
    b.lancer()
    attendre(lambda: b.revelations == 1, "horloge synchronisée")


def heure_sans_serveur(b):
    """Réseau local sans serveur de temps, heure juste : la liaison se fait après cinq minutes."""
    b.env["ST_HORLOGE_ETAT"] = "non"
    b.lancer()
    assert b.debut()["message_code"] == "clock" and not b.ouvertures
    b.env["ST_BANC_MONOTONE"] = "301"
    b.lancer()
    attendre(lambda: b.revelations == 1, "essai avec une heure plausible", 20)
    # Le hub juge l'heure trop décalée : attendre encore, sans abandonner ni insister.
    b.faute = "signature"
    b.avancer(305)
    attendre(lambda: b.etape()["message_code"] == "clock", "refus de l'heure")
    n = b.gets
    time.sleep(3)
    assert b.gets == n and not json.loads(b.livre.read_text())["request"]["stopped"]


def heure_inconnue(b):
    b.env["ST_HORLOGE_ETAT"] = "inconnu"
    b.lancer()
    assert b.debut()["state"] == "pending" and b.ouvertures == 1


def chemin_relatif(b):
    b.arret()
    b.fichier = Path("station.toml")
    b.proc = None
    b.lancer()
    assert b.debut()["state"] == "pending" and b.livre.exists() and b.cle.exists()
    b.fichier = b.d / "station.toml"


if __name__ == "__main__":
    assert {nom for _, nom in socket.if_nameindex()} == {"lo"}, "Lancer make essai-appairage-durable"
    os.umask(0o077)
    erreurs = []
    for cas in (attente, autorite, delais, changements, confirmation, tronquee, coupure, horloge,
                port_absent, port_auxiliaire, serie, sans_numero, autre_numero, renommage, pendant_accord, decoupees,
                remise_expiree, refus_confirmation, cle_indisponible, groupe, chaine_supprimee,
                renommage_en_attente, refus_apres_401, messages_reponse, abandon, abandon_hub_muet, abandon_apres_ouverture,
                abandon_apres_accord, retrait_non_confirme, abandon_puis_reglages, port_des_stations, confirmation_inconnue, stockage_interrompu,
                reglage_illisible, confirmation_horloge, confirmation_expiree, sortie_en_conflit, attente_longue,
                heure_sans_serveur, heure_inconnue, chemin_relatif):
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

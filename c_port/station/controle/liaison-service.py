# SPDX-License-Identifier: AGPL-3.0-or-later
"""Client permanent du Hub par nom et par IP, flux NTRIP 2 sans position de base."""
import ast
import base64
import contextlib
import http.client
import http.server
import json
import os
from pathlib import Path
import secrets
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time

IP = "127.0.0.1"


def mesure():
    source = Path(__file__).with_name("detection-service.py")
    arbre = ast.parse(source.read_text(encoding="utf-8"), str(source))
    arbre.body = [f for f in arbre.body if isinstance(f, ast.FunctionDef) and f.name == "msm7"]
    valeurs = {}
    exec(compile(arbre, str(source), "exec"), valeurs)
    return valeurs["msm7"](int(time.time()))


def certificats(d, nom):
    def openssl(*args):
        subprocess.run(["openssl", *args], cwd=d, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)

    # Une seule identité dans le SAN. Pour hub.test le certificat ne porte
    # donc pas l'adresse de résolution 127.0.0.1.
    san = "IP:" + nom if nom == IP else "DNS:" + nom
    (d / "extension").write_text(f"subjectAltName={san}\nbasicConstraints=critical,CA:FALSE\n")
    openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
            "-subj", "/CN=AC du banc", "-keyout", "ac.key", "-out", "ac.pem")
    openssl("req", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=Banc", "-keyout", "hub.key", "-out", "hub.csr")
    openssl("x509", "-req", "-in", "hub.csr", "-CA", "ac.pem", "-CAkey", "ac.key", "-CAcreateserial",
            "-days", "1", "-out", "hub.pem", "-extfile", "extension")
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.minimum_version = ssl.TLSVersion.TLSv1_2
    tls.load_cert_chain(d / "hub.pem", d / "hub.key")
    return tls


def parcours(nom, d, pile):
    jeton = "st1." + secrets.token_hex(6) + "." + secrets.token_hex(16)
    mot = secrets.token_hex(16)
    tls = certificats(d, nom)
    sni, demandes = [], []
    tls.set_servername_callback(lambda sock, host, ctx: sni.append(host))

    class Hub(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_POST(self):
            self.rfile.read(int(self.headers.get("Content-Length", 0)))
            if self.path != "/api/v1/reports" or self.headers.get("Authorization") != "Bearer " + jeton:
                self.send_error(403)
                return
            self.do_GET()

        def do_GET(self):
            demandes.append((self.path, self.headers["Host"], self.headers["Authorization"] == "Bearer " + jeton))
            reponse = {"api_version": "1.0", "hub_instance_id": "simulation"} if self.path == "/api/v1/meta" else {}
            donnees = json.dumps(reponse).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(donnees)))
            self.end_headers()
            self.wfile.write(donnees)

    hub = pile.enter_context(http.server.ThreadingHTTPServer((IP, 0), Hub))
    hub.socket = tls.wrap_socket(hub.socket, server_side=True)
    threading.Thread(target=hub.serve_forever, daemon=True).start()
    pile.callback(hub.shutdown)
    recepteur = pile.enter_context(socket.create_server((IP, 0)))
    sortie = pile.enter_context(socket.create_server((IP, 0)))
    recepteur.settimeout(25)
    sortie.settimeout(15)
    with socket.socket() as sock:
        sock.bind((IP, 0))
        port = sock.getsockname()[1]
    autorite = f"{nom}:{hub.server_port}"
    cfg = d / "station.toml"
    # Ni section pipeline.station, ni message RTCM 1005 ou 1006.
    cfg.write_text(f'[station]\nname = "Banc"\n[api]\nlisten = "{IP}:{port}"\n'
                   f'[[pipeline]]\nid = "base"\n[[pipeline.input]]\nkind = "tcp"\n'
                   f'address = "{IP}:{recepteur.getsockname()[1]}"\n'
                   f'[[pipeline.output]]\nkind = "ntrip"\nhost = "{nom}"\nport = {sortie.getsockname()[1]}\n'
                   'mountpoint = "ESSAI"\nuser = "base"\npassword_file = "secrets/mot"\nversion = 2\n'
                   f'[[hub]]\nurl = "https://{autorite}"\npipeline = "base"\n'
                   'token_file = "secrets/jeton"\nca_file = "ac.pem"\nevents = false\nreports = false\nupdate = false\n')
    (d / "secrets").mkdir()
    (d / "secrets/jeton").write_text(jeton)
    (d / "secrets/mot").write_text(mot)
    env = dict(PATH=os.environ["PATH"], HOME=str(d), STATION_BASE_DIR=str(d), ST_HORLOGE_ETAT="synchro",
               LD_PRELOAD=str(Path(sys.argv[2]).resolve()))
    for cle in ("STATION_DEV_DIR", "STATION_SYS_DIR", "STATION_SERIAL_BY_ID", "STATION_SERIAL_BY_PATH", "STATION_SERIAL_PATH"):
        (d / cle).mkdir()
        env[cle] = str(d / cle)
    proc = subprocess.Popen([Path(sys.argv[1]).resolve(), "--config", cfg], cwd=d, env=env)
    try:
        entree = pile.enter_context(recepteur.accept()[0])
        trame = mesure()
        entree.sendall(trame)
        fin = time.monotonic() + 15
        while True:
            sortie.settimeout(max(.1, fin - time.monotonic()))
            source = pile.enter_context(sortie.accept()[0])
            source.settimeout(8)
            f = pile.enter_context(source.makefile("rb"))
            try:
                ligne = f.readline(4096)
            except ConnectionResetError:
                ligne = b""
            if ligne:
                break
            assert time.monotonic() < fin, "aucune donnée de publication"
        assert ligne == b"POST /ESSAI HTTP/1.1\r\n"
        entetes = http.client.parse_headers(f)
        assert entetes["Host"] == nom and entetes["Ntrip-Version"] == "Ntrip/2.0"
        assert entetes["Authorization"] == "Basic " + base64.b64encode(f"base:{mot}".encode()).decode()
        assert entetes["Transfer-Encoding"] == "chunked"
        source.sendall(b"HTTP/1.1 200 OK\r\nNtrip-Version: Ntrip/2.0\r\n\r\n")
        assert int(f.readline(64), 16) == len(trame)
        assert f.read(len(trame)) == trame and f.read(2) == b"\r\n"
        fin = time.monotonic() + 20
        while not any(r[0] == "/api/v1/station/status" for r in demandes) and time.monotonic() < fin:
            time.sleep(.1)
        assert ("/api/v1/station/status", autorite, True) in demandes, demandes
        assert demandes[0][0] == "/api/v1/meta" and all(h == autorite for _, h, _ in demandes)
        assert sni and set(sni) == {None if nom == IP else nom}, sni
        print(f"{nom} : TLS et port conservés, première mesure MSM7 transmise sans position")
    finally:
        proc.terminate()
        try:
            assert proc.wait(25) == 0
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            raise


if __name__ == "__main__":
    if {nom for _, nom in socket.if_nameindex()} != {"lo"}:
        sys.exit("Lancer make essai-liaison-service en réseau isolé")
    os.umask(0o077)
    for hote in ("hub.test", IP):
        with tempfile.TemporaryDirectory() as dossier, contextlib.ExitStack() as ressources:
            parcours(hote, Path(dossier), ressources)

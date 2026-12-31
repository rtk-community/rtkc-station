# SPDX-License-Identifier: AGPL-3.0-or-later
"""Essai court sur un vrai Windows, un vrai Mac ou Linux, sur 127.0.0.1 à 127.0.0.6 seulement (--essai-local).

    python essais/essai_local.py <programme> [--bureau <dossier>] [--lance "<préfixe>"]

macOS : d'abord « sudo ifconfig lo0 alias 127.0.0.2 » et « … 127.0.0.3 ». Sous Windows le raccourci va
sur le vrai Bureau : l'essai refuse de partir si un raccourci « RTKC Station » s'y trouve déjà, et
n'efface que les siens. L'essai complet, dans des réseaux isolés, est essai.py (Linux)."""
import argparse, http.client, json, os, plistlib, shlex, shutil, socketserver, subprocess, sys, tempfile, threading, time
from pathlib import Path

A = argparse.ArgumentParser()
A.add_argument("prog"); A.add_argument("--bureau"); A.add_argument("--lance", default=""); A.add_argument("--format", choices=("url", "webloc", "desktop"))
A = A.parse_args()
if sys.stdout.encoding.lower() != "utf-8": sys.stdout.reconfigure(encoding="utf-8")
FORMAT = A.format or {"win32": "url", "darwin": "webloc"}.get(sys.platform, "desktop")
faux = vus = 0


def V(nom, ok, plus=""):
    global faux, vus
    vus += 1; faux += not ok
    print(("ok    " if ok else "FAUX  ") + nom, "" if ok else plus, flush=True)


def serveur(ip, nom):
    class H(socketserver.BaseRequestHandler):
        def handle(s):
            d = b""
            while b"\r\n\r\n" not in d:
                k = s.request.recv(4096)
                if not k: return
                d += k
            c = d.split()[1]
            r = {b"/": b"HTTP/1.0 302 Found\r\nlocation: /vigie/accueil.html\r\n\r\n",
                 b"/vigie/accueil.html": "HTTP/1.0 200 OK\r\n\r\n<title>RTKC Station — État</title>".encode(),
                 b"/api/status": b'HTTP/1.0 200 OK\r\n\r\n{"a":1,"name":"' + nom + b'"}'}
            s.request.sendall(r.get(c, b"HTTP/1.0 404 Non\r\n\r\n"))
    class S(socketserver.ThreadingTCPServer): allow_reuse_address = os.name != "nt"; daemon_threads = True
    threading.Thread(target=S((ip, 8080), H).serve_forever, daemon=True).start()


tmp = Path(tempfile.mkdtemp(prefix="ts-local-"))
env = dict(os.environ)
if A.bureau: bureau = Path(A.bureau)
elif sys.platform == "win32":
    bureau = Path(subprocess.run(["powershell", "-NoProfile", "-Command", "[Console]::OutputEncoding=[Text.Encoding]::UTF8; [Environment]::GetFolderPath('Desktop')"],
                                 capture_output=True, encoding="utf-8", check=True).stdout.strip())
else:
    bureau = tmp / "Desktop"; bureau.mkdir(); env["HOME"] = str(tmp); env.pop("XDG_CONFIG_HOME", None)
if list(bureau.glob("RTKC Station*")): sys.exit(f"Des raccourcis « RTKC Station » existent déjà dans {bureau} : essai refusé, rien n'est touché.")

serveur("127.0.0.2", b"Nord <b>"); serveur("127.0.0.3", b"Sud")
p = subprocess.Popen([*shlex.split(A.lance), str(Path(A.prog).resolve()), "--sans-navigateur", "--essai-local"], stdout=subprocess.PIPE, env=env)
try:
    url = p.stdout.readline().decode().strip(); _, _, hote, jeton, _ = url.split("/")

    def req(m, c, h=hote, j=jeton):
        x = http.client.HTTPConnection("127.0.0.1", int(hote.split(":")[1]), timeout=15)
        x.putrequest(m, f"/{j}/{c}", skip_host=True); x.putheader("Host", h); x.putheader("Content-Length", "0"); x.endheaders()
        r = x.getresponse(); return r.status, r.read()

    js = lambda m, c: json.loads(req(m, c)[1])
    fin = time.time() + 60
    while not (e := js("GET", "etat"))["fini"] and time.time() < fin: time.sleep(.2)
    V("deux Stations trouvées", {(x["ip"], x["port"], x["nom"]) for x in e["stations"]} == {("127.0.0.2", 8080, "Nord <b>"), ("127.0.0.3", 8080, "Sud")}, str(e))
    V("page servie", b"Trouver ma Station" in req("GET", "")[1] and b"GNU AFFERO" in req("GET", "licences")[1])
    V("mauvais jeton, autre hôte : refusés", req("GET", "etat", j="0" * 32)[0] == 404 and req("GET", "etat", h="attaquant.example")[0] == 404)
    f = bureau / f"RTKC Station.{FORMAT}"
    V("raccourci écrit sur le Bureau", js("POST", "creer/127.0.0.2:8080") == {"r": "fait"} and f.is_file(), str(f))
    o = f.read_bytes() if f.is_file() else b""
    adresse = {"url": lambda: o.decode().split("URL=")[1].strip(), "webloc": lambda: plistlib.loads(o)["URL"],
               "desktop": lambda: o.decode().split("xdg-open ")[1].strip()}[FORMAT]
    V("raccourci vers la bonne adresse", bool(o) and adresse() == "http://127.0.0.2:8080/", str(o))
    V("deuxième clic : déjà là", js("POST", "creer/127.0.0.2:8080") == {"r": "deja"})
    V("autre Station : question posée", js("POST", "creer/127.0.0.3:8080") == {"r": "autre", "ancienne": "127.0.0.2:8080"})
    V("garder les deux", js("POST", "ajouter/127.0.0.3:8080") == {"r": "fait"} and (bureau / f"RTKC Station 127-0-0-3.{FORMAT}").is_file())
    V("remplacer", js("POST", "remplacer/127.0.0.3:8080") == {"r": "fait"} and b"127.0.0.3" in f.read_bytes())
    f.write_bytes(b"a moi")
    V("fichier de la personne jamais touché", js("POST", "remplacer/127.0.0.2:8080") == {"r": "nom-pris"} and f.read_bytes() == b"a moi")
    V("rien d'autre sur le Bureau", len(list(bureau.glob("RTKC Station*"))) == 2)
    t = time.time(); req("POST", "fermee")
    try: V("s'arrête seul quand la page est fermée", p.wait(30) == 0 and time.time() - t > 3, str(p.returncode))
    except subprocess.TimeoutExpired: V("s'arrête seul quand la page est fermée", False)
finally:
    if p.poll() is None: p.kill()
    for x in bureau.glob("RTKC Station*"): x.unlink()
    shutil.rmtree(tmp, ignore_errors=True)
print(f"essai_local.py : {vus} vérifications, {faux} fausses")
sys.exit(bool(faux))

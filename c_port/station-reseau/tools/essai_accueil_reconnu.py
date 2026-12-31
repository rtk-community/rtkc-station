# SPDX-License-Identifier: AGPL-3.0-or-later
"""« Trouver ma Station » reconnaît une Station à deux réponses (c_port/trouver-station) : « / » renvoie
(302) vers « /vigie/accueil.html », et cette page porte le titre « RTKC Station — ». En changer une rendrait
les Stations introuvables. Station réelle sur 127.0.0.1.

    python3 -I essai_accueil_reconnu.py <rtkc-station>"""
import os, socket, subprocess, sys, tempfile, time
from pathlib import Path


def libre():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def lit(port, chemin):
    with socket.create_connection(("127.0.0.1", port), timeout=10) as s:
        s.sendall(f"GET {chemin} HTTP/1.0\r\nHost: 127.0.0.1:{port}\r\n\r\n".encode())
        d = b""
        while k := s.recv(65536):
            d += k
    return d


with tempfile.TemporaryDirectory() as t:
    d = Path(t)
    api, entree, sortie = libre(), libre(), libre()
    (d / "station.toml").write_text(
        f'version = 1\n[station]\nname = "Essai"\n[api]\nlisten = "127.0.0.1:{api}"\n[[pipeline]]\nid = "a"\n'
        f'[[pipeline.input]]\nkind = "tcp"\naddress = "127.0.0.1:{entree}"\n'
        f'[[pipeline.output]]\nkind = "tcp_server"\nlisten = "127.0.0.1:{sortie}"\n')
    with open(d / "log", "w") as journal:
        p = subprocess.Popen([sys.argv[1]], cwd=d, stdout=journal, stderr=subprocess.STDOUT,
                             env={"PATH": os.environ["PATH"], "HOME": t, "STATION_CONFIG": str(d / "station.toml")})
    try:
        for _ in range(200):
            try:
                racine = lit(api, "/")
                break
            except OSError:
                time.sleep(.1)
        else:
            sys.exit("Station injoignable : " + (d / "log").read_text()[-2000:])
        tete = racine.split(b"\r\n\r\n")[0].split(b"\r\n")
        assert tete[0].split(b" ")[1] == b"302", tete[0]
        assert any(l.lower().startswith(b"location:") and l.split(b":", 1)[1].strip() == b"/vigie/accueil.html"
                   for l in tete[1:]), tete
        page = lit(api, "/vigie/accueil.html")
        assert page.split(b" ")[1] == b"200" and "<title>RTKC Station — ".encode() in page[:4096], page[:600]
    finally:
        p.terminate()
        p.wait(30)
print("accueil reconnu par « Trouver ma Station » : redirection et titre")

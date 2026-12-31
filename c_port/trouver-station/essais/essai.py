# SPDX-License-Identifier: AGPL-3.0-or-later
"""Essai de bout en bout, dans des espaces réseau isolés (ip netns, root) : aucun paquet ne sort.

    python3 -I essais/essai.py <programme> [--station <rtkc-station>] [--lance "<préfixe>"]
    python3 -I essais/essai.py <programme> --navigateur <dossier des captures, ou ->   (CSP_CHROME, NODE_PATH)

Le programme tourne dans l'espace « pc » (192.168.77.10/24), les autres machines dans « lan »."""
import argparse, http.client, json, os, shlex, shutil, signal, socketserver, stat, subprocess, sys, tempfile, threading, time
from pathlib import Path

A = argparse.ArgumentParser()
A.add_argument("prog"); A.add_argument("--station"); A.add_argument("--lance", default="")
A.add_argument("--navigateur", metavar="IMAGES", help="essaie seulement la page, dans Chromium ; dossier des captures, ou -")
A = A.parse_args(); A.prog = str(Path(A.prog).resolve())
PC, LAN = f"ts{os.getpid()}pc", f"ts{os.getpid()}lan"
faux = vus = 0


class Fini(Exception): pass


signal.signal(signal.SIGTERM, lambda *_: sys.exit("arrêté"))  # un essai coupé retire aussi ses espaces réseau


def V(nom, ok, plus=""):
    global faux, vus
    vus += 1
    faux += not ok
    print(("ok    " if ok else "FAUX  ") + nom, "" if ok else plus, flush=True)


def ip(*a):
    subprocess.run(["ip", *a], check=True)


CLONE_NEWNET = 0x40000000
RECU, LIBRE = {}, threading.Lock()


def dans(ns, f):
    """Exécute f dans un fil placé dans l'espace réseau ns (os.setns : par fil)."""
    r = []
    def g():
        with open(f"/run/netns/{ns}") as h:
            os.setns(h.fileno(), CLONE_NEWNET)
        r.append(f())
    t = threading.Thread(target=g); t.start(); t.join()
    return r[0] if r else None


def rep(code, corps=b"", *entetes):
    return b"".join([b"HTTP/1.0 %s\r\n" % code, *[e + b"\r\n" for e in entetes], b"\r\n", corps])


BON = rep(b"302 Found", b"", b"location: /vigie/accueil.html")
TITRE = "<!doctype html><title>RTKC Station — État</title>".encode()


def serveur(adresse, f, lent=False):
    """f(chemin) -> octets, ou None : ne répond jamais ; lent : un octet toutes les 0,2 s."""
    class H(socketserver.BaseRequestHandler):
        def handle(s):
            d = b""
            while b"\r\n\r\n" not in d:
                k = s.request.recv(4096)
                if not k: return
                d += k
            with LIBRE: RECU.setdefault(adresse, []).append(d)
            r = f(d.split()[1].decode())
            if r is None:
                time.sleep(8); return
            try:
                if not lent: s.request.sendall(r)
                for o in r if lent else b"": s.request.sendall(bytes([o])); time.sleep(.2)
            except OSError: pass
    class S(socketserver.ThreadingTCPServer):
        allow_reuse_address = daemon_threads = True
    s = dans(LAN, lambda: S(adresse, H))
    threading.Thread(target=s.serve_forever, daemon=True).start()
    return s


def station(nom):
    corps = b'{"edition":"station","edition_name":"Station","version":"1","name":' + nom + b',"now_ms":1}'
    return lambda c: BON if c == "/" else rep(b"200 OK", TITRE) if c == "/vigie/accueil.html" else rep(b"200 OK", corps)


class Prog:
    def __init__(s, maison, *a):
        env = {"HOME": str(maison), "PATH": "/usr/bin:/bin", "LANG": "C.UTF-8"}
        for k in ("WINEPREFIX", "WINEDLLPATH", "WINELOADER", "WINESERVER", "LD_LIBRARY_PATH", "WINEDEBUG"):
            if k in os.environ: env[k] = os.environ[k]
        s.err = tempfile.TemporaryFile()
        s.p = subprocess.Popen(["ip", "netns", "exec", PC, *shlex.split(A.lance), A.prog, "--sans-navigateur", *a],
                               stdout=subprocess.PIPE, stderr=s.err, env=env, cwd="/")
        s.url = s.p.stdout.readline().decode().strip()
        _, _, s.hote, s.jeton, _ = s.url.split("/")

    def req(s, m, c, hote=None, brut=False):
        def f():
            h = http.client.HTTPConnection("127.0.0.1", int(s.hote.split(":")[1]), timeout=10)
            h.putrequest(m, c if brut else f"/{s.jeton}/{c}", skip_host=True)
            h.putheader("Host", hote or s.hote); h.putheader("Content-Length", "0"); h.endheaders()
            r = h.getresponse(); return r.status, r.read(), r.headers
        return dans(PC, f)

    def js(s, m, c): return json.loads(s.req(m, c)[1])

    def attend(s, delai=60):
        t = time.time()
        while time.time() - t < delai:
            e = s.js("GET", "etat")
            if e["fini"]: return e, time.time() - t
            time.sleep(.2)
        raise SystemExit("recherche jamais finie")

    def geste(s, mode, ipa, port=8080): return s.js("POST", f"{mode}/{ipa}:{port}")

    def fin(s):
        s.req("POST", "fermee")
        t = time.time()
        try: s.p.wait(20)
        except subprocess.TimeoutExpired: s.p.kill(); return None
        s.err.seek(0)
        if s.p.returncode: V("sortie propre (mémoire comprise)", False, s.err.read().decode(errors="replace")[-3000:])
        return time.time() - t


def page(maison, scenario):
    """La page dans un vrai navigateur (navigateur.cjs), puis l'arrêt du programme sans autre demande."""
    p = Prog(maison)
    env = {k: os.environ[k] for k in ("NODE_PATH", "CSP_CHROME", "PLAYWRIGHT") if k in os.environ} | {"PATH": os.environ["PATH"], "HOME": str(tmp)}
    r = subprocess.run(["ip", "netns", "exec", PC, "node", str(Path(__file__).with_name("navigateur.cjs")), p.url, A.navigateur, scenario], env=env, timeout=240)
    V(f"page, {scenario}", r.returncode == 0)
    t = time.time()
    try: p.p.wait(30)
    except subprocess.TimeoutExpired: p.p.kill()
    V("navigateur fermé : le programme s'arrête seul", p.p.returncode == 0 and time.time() - t < 10, f"{p.p.returncode} {time.time() - t:.0f} s")


tmp = Path(tempfile.mkdtemp(prefix="ts-essai-"))
vraies = []
try:
    for n in (PC, LAN): ip("netns", "add", n); ip("-n", n, "link", "set", "lo", "up")
    v = f"tsv{os.getpid() % 100000}"
    ip("link", "add", v + "a", "type", "veth", "peer", "name", v + "b")
    ip("link", "set", v + "a", "netns", PC); ip("link", "set", v + "b", "netns", LAN)
    ip("-n", PC, "link", "set", v + "a", "name", "eth0"); ip("-n", LAN, "link", "set", v + "b", "name", "eth0")
    ip("-n", PC, "addr", "add", "192.168.77.10/24", "dev", "eth0"); ip("-n", PC, "link", "set", "eth0", "up")
    ip("-n", LAN, "link", "set", "eth0", "up")
    for k in (*range(20, 28), 254, *range(100, 118)): ip("-n", LAN, "addr", "add", f"192.168.77.{k}/24", "dev", "eth0")
    # Un VPN dans « pc » : jamais essayé.
    ip("-n", PC, "link", "add", "tun0", "type", "veth", "peer", "name", "autre"); ip("-n", PC, "addr", "add", "10.8.0.2/24", "dev", "tun0")
    ip("-n", PC, "link", "set", "tun0", "up"); ip("-n", PC, "link", "set", "autre", "up")

    serveur(("192.168.77.20", 8080), station(b'"Base \\"Nord\\" <img src=x onerror=alert(1)>"'))
    serveur(("192.168.77.21", 8080), station(b'"../../piege\\n[X]"'))
    serveur(("192.168.77.22", 8080), lambda c: rep(b"302 Found", b"", b"location: http://192.168.77.254:9/vigie/accueil.html"))
    serveur(("192.168.77.23", 8080), lambda c: rep(b"200 OK", b"<title>Box</title>"))
    serveur(("192.168.77.24", 8080), lambda c: None)
    serveur(("192.168.77.25", 8080), lambda c: BON if c == "/" else rep(b"200 OK", b"A" * (50 << 20)))
    serveur(("192.168.77.26", 8099), station(b'"Port change"'))
    goutte = lambda c: BON if c == "/" else (b"HTTP/1.0 200 OK\r\n\r\n" + b" " * 40 + TITRE)
    serveur(("192.168.77.27", 8080), goutte, lent=True)
    if A.station:
        # Une Station d'origine, et une à lecture protégée sur un autre port : son nom n'est pas public.
        for ipa, port, nom, plus in (("192.168.77.30", 8080, "Vraie", ""), ("192.168.77.31", 8099, "Protegee", 'user = "admin"\npassword_file = "mdp"\n')):
            ip("-n", LAN, "addr", "add", ipa + "/24", "dev", "eth0")
            d = tmp / nom; d.mkdir(); (d / "mdp").write_text("motdepasse-d-essai\n"); (d / "mdp").chmod(0o600)
            (d / "station.toml").write_text(
                f'version = 1\n[station]\nname = "{nom}"\n[api]\nlisten = "{ipa}:{port}"\n{plus}[[pipeline]]\nid = "a"\n'
                f'[[pipeline.input]]\nkind = "tcp"\naddress = "127.0.0.1:25201"\n[[pipeline.output]]\nkind = "tcp_server"\nlisten = "127.0.0.1:{17000 + port}"\n')
            vraies.append(subprocess.Popen(["ip", "netns", "exec", LAN, A.station], cwd=d, stdout=open(d / "log", "w"), stderr=subprocess.STDOUT,
                                           env={"PATH": "/usr/bin:/bin", "HOME": str(d), "STATION_CONFIG": str(d / "station.toml")}))
        time.sleep(4)
        for v, nom in zip(vraies, ("Vraie", "Protegee")):
            if v.poll() is not None: sys.exit(f"Station {nom} arrêtée : " + (tmp / nom / "log").read_text()[-2000:])

    maison = tmp / "Zoé Durand"; bureau = maison / "Mes documents" / "Bureau"; bureau.mkdir(parents=True)
    (maison / ".config").mkdir()
    (maison / ".config/user-dirs.dirs").write_text('XDG_DESKTOP_DIR="$HOME/Mes documents/Bureau"\n')
    if A.navigateur:
        page(maison, "deux")
        V("raccourcis écrits par la page", sorted(x.name for x in bureau.iterdir()) == ["RTKC Station 192-168-77-21.desktop", "RTKC Station.desktop"])
        ip("-n", PC, "addr", "del", "192.168.77.10/24", "dev", "eth0"); ip("-n", PC, "addr", "add", "192.168.78.10/24", "dev", "eth0")
        ip("-n", LAN, "addr", "add", "192.168.78.42/24", "dev", "eth0")
        serveur(("192.168.78.42", 8080), station('"Base de la ferme"'.encode())); page(maison, "une")
        ip("-n", PC, "addr", "del", "192.168.78.10/24", "dev", "eth0"); ip("-n", PC, "addr", "add", "192.168.79.10/24", "dev", "eth0")
        page(maison, "aucune")
        ip("-n", PC, "addr", "del", "192.168.79.10/24", "dev", "eth0"); ip("-n", PC, "addr", "add", "192.168.78.10/24", "dev", "eth0")
        for x in bureau.iterdir(): x.unlink()
        (bureau / "RTKC Station.desktop").write_text("à moi")
        page(maison, "nom-pris")
        V("fichier gardé, second raccourci à côté", sorted(x.name for x in bureau.iterdir()) == ["RTKC Station 192-168-78-42.desktop", "RTKC Station.desktop"]
          and (bureau / "RTKC Station.desktop").read_text() == "à moi")
        foule = [serveur((f"192.168.77.{100 + k}", 8080), station(b'"Base ' + str(k + 1).encode() + b'"')) for k in range(18)]
        ip("-n", PC, "addr", "del", "192.168.78.10/24", "dev", "eth0"); ip("-n", PC, "addr", "add", "192.168.77.10/24", "dev", "eth0")
        page(maison, "foule")
        ip("-n", PC, "link", "set", "eth0", "down")
        page(maison, "inutilisable")
        raise Fini
    p = Prog(maison)
    e, duree = p.attend()
    trouve = {x["ip"]: x["nom"] for x in e["stations"]}
    attendu = {"192.168.77.20": 'Base "Nord" <img src=x onerror=alert(1)>', "192.168.77.21": ""}  # nom avec un saut de ligne : tu, la Station reste
    if A.station: attendu["192.168.77.30"] = "Vraie"
    V("Stations trouvées, fausses réponses écartées", trouve == attendu, f"{trouve}")
    V(f"réseau de 254 adresses en {duree:.1f} s, au plus 100 par seconde", 2.4 <= duree < 15 and e["total"] == 254, str(e["total"]))
    V("carte du VPN ignorée", [c["ip"] for c in e["cartes"]] == ["192.168.77.10"], str(e["cartes"]))
    V("liste complète : rien à signaler", e.get("trop") is False and e.get("inutilisable") is False, str(e))
    tout = b"".join(b"".join(x) for x in RECU.values())
    V("aucun mot de passe, cookie ni POST vers le réseau", not any(m in tout.lower() for m in (b"authorization", b"cookie", b"post ", b"password")))
    V("réponse au goutte-à-goutte abandonnée", len(RECU[("192.168.77.27", 8080)]) == 1, str(len(RECU[("192.168.77.27", 8080)])))
    V("redirection piégée jamais suivie", len(RECU[("192.168.77.22", 8080)]) == 1)

    s, page, h = p.req("GET", "")
    V("page servie avec ses protections", s == 200 and b"Trouver ma Station" in page and "default-src 'none'" in h["Content-Security-Policy"])
    V("mauvais jeton refusé", p.req("GET", "/" + "0" * 32 + "/etat", brut=True)[0] == 404 and p.req("GET", "/", brut=True)[0] == 404)
    V("autre nom d'hôte refusé", p.req("GET", "etat", hote="attaquant.example")[0] == 404)
    V("raccourci par GET refusé", p.req("GET", "creer/192.168.77.20:8080")[0] == 404 and not list(bureau.iterdir()))
    V("adresse hors de la liste refusée", all(p.req("POST", f"creer/{x}")[0] == 404 for x in (
        "192.168.77.23:8080", "192.168.77.20:80", "192.168.77.20", "192.168.77.20:8080/", "1", "")) and not list(bureau.iterdir()))
    s, lic, _ = p.req("GET", "licences")
    V("licences lisibles depuis la page", s == 200 and all(m in lic.decode() for m in ("GNU AFFERO", "musl", "mingw-w64", "Zig contributors")))
    ecoute = subprocess.run(["ip", "netns", "exec", PC, "ss", "-Hltn"], capture_output=True, text=True).stdout.split("\n")
    V("écoute sur 127.0.0.1 seulement", all("127.0.0.1:" in l for l in ecoute if l), str(ecoute))

    lnk = bureau / "RTKC Station.desktop"
    r = p.geste("creer", "192.168.77.20")
    V("raccourci écrit dans le Bureau déplacé", r == {"r": "fait"} and lnk.read_text().endswith("Exec=xdg-open http://192.168.77.20:8080/\n"), str(r))
    V("raccourci exécutable, seul fichier du bureau", lnk.stat().st_mode & stat.S_IXUSR and [x.name for x in bureau.iterdir()] == [lnk.name])
    V("deuxième clic : déjà là", p.geste("creer", "192.168.77.20") == {"r": "deja"})
    k = "192.168.77.21"
    r = p.geste("creer", k)
    V("autre adresse : question posée, rien d'écrit", r == {"r": "autre", "ancienne": "192.168.77.20:8080"} and "77.20" in lnk.read_text(), str(r))
    V("garder les deux", p.geste("ajouter", k) == {"r": "fait"} and (bureau / "RTKC Station 192-168-77-21.desktop").exists())
    V("remplacer", p.geste("remplacer", k) == {"r": "fait"} and "77.21" in lnk.read_text())
    lnk.write_text("à moi")
    V("fichier de la personne jamais écrasé", p.geste("remplacer", k) == {"r": "nom-pris"} and lnk.read_text() == "à moi")
    lnk.unlink(); (tmp / "cible").write_text("x"); lnk.symlink_to(tmp / "cible")
    V("lien symbolique jamais suivi", p.geste("remplacer", k) == {"r": "nom-pris"} and (tmp / "cible").read_text() == "x")
    V("rien d'autre dans le bureau", len(list(bureau.iterdir())) == 2, str(list(bureau.iterdir())))
    if A.station:
        lnk.unlink()
        V("raccourci de la vraie Station", p.geste("creer", "192.168.77.30") == {"r": "fait"})

    p.req("POST", "chercher/8099")
    e, _ = p.attend()
    V("port choisi", ("192.168.77.26", 8099) in [(x["ip"], x["port"]) for x in e["stations"]] and e["total"] == 508, str(e))
    if A.station:
        V("vraie Station à lecture protégée, port changé : trouvée, nom non public", {"ip": "192.168.77.31", "port": 8099, "nom": ""} in e["stations"], str(e["stations"]))
    V("port faux refusé", all(p.req("POST", "chercher/" + x)[0] == 404 for x in ("70000", "0", "80a", "8080%20")))
    for onglet in ("premier", "second"): p.req("GET", "etat/" + onglet)
    p.req("POST", "fermee/second"); time.sleep(8)
    V("un onglet fermé, l'autre ouvert : le programme continue", p.p.poll() is None)
    p.req("POST", "fermee/premier"); t = time.time()
    try: p.p.wait(12)
    except subprocess.TimeoutExpired: pass
    V("dernier onglet fermé : le programme s'arrête", p.p.poll() == 0 and 4 <= time.time() - t < 10, f"{p.p.poll()} {time.time() - t:.0f} s")
    if p.p.poll() is None: p.p.kill()
    p = Prog(maison); p.attend()
    n = p.fin()
    V("s'arrête seul quand la page est fermée", n is not None and 4 <= n < 10 and p.p.returncode == 0, f"{n} {p.p.returncode}")

    # Plus de 16 Stations : liste bornée, rien ne casse. Puis plus aucune : dit, sans erreur.
    foule = [serveur((f"192.168.77.{100 + k}", 8080), station(b'"' + b"n" * (80 + k) + b'"')) for k in range(18)]
    p = Prog(maison); e, _ = p.attend(); p.fin()
    V("dix-huit Stations de plus : seize au plus dans la liste", len(e["stations"]) == 16, str(len(e["stations"])))
    V("liste coupée : le programme le dit", e.get("trop") is True, str(e.get("trop")))
    ip("-n", PC, "addr", "del", "192.168.77.10/24", "dev", "eth0"); ip("-n", PC, "addr", "add", "192.168.78.10/24", "dev", "eth0")
    p = Prog(maison); e, _ = p.attend(); p.fin()
    V("aucune Station", e["stations"] == [] and len(e["cartes"]) == 1 and e["total"] == 254, str(e))
    ip("-n", PC, "link", "set", "eth0", "down")
    p = Prog(maison); e, duree = p.attend(); p.fin()
    V("aucun réseau : dit tout de suite", e["cartes"] == [] and e["total"] == 0 and duree < 2, str(e))
    V("VPN seul : des cartes, mais aucune utilisable", e.get("inutilisable") is True, str(e))
    ip("-n", PC, "link", "set", "tun0", "down")
    p = Prog(maison); e, _ = p.attend(); p.fin()
    V("plus aucune carte : relié à aucun réseau", e["cartes"] == [] and e.get("inutilisable") is False, str(e))
    ip("-n", PC, "link", "add", "usb0", "type", "veth", "peer", "name", "usbb")
    for n in ("usb0", "usbb"): ip("-n", PC, "link", "set", n, "up")
    ip("-n", PC, "addr", "add", "169.254.7.9/16", "broadcast", "169.254.255.255", "dev", "usb0")
    p = Prog(maison); e, _ = p.attend(); p.fin()
    V("adresse 169.254 seule : inutilisable", e["cartes"] == [] and e.get("inutilisable") is True, str(e))
    ip("-n", PC, "link", "del", "usb0"); ip("-n", PC, "link", "set", "tun0", "up")
    ip("-n", PC, "link", "set", "eth0", "up"); ip("-n", PC, "addr", "del", "192.168.78.10/24", "dev", "eth0"); ip("-n", PC, "addr", "add", "192.168.77.10/24", "dev", "eth0")

    # La carte du réseau est un pont (routeur, commutateur externe) : gardé s'il porte la passerelle, ou seul.
    ip("-n", PC, "addr", "del", "192.168.77.10/24", "dev", "eth0")
    ip("-n", PC, "link", "add", "br-lan", "type", "bridge"); ip("-n", PC, "link", "set", "eth0", "master", "br-lan")
    ip("-n", PC, "addr", "add", "192.168.77.10/24", "broadcast", "192.168.77.255", "dev", "br-lan"); ip("-n", PC, "link", "set", "br-lan", "up")
    time.sleep(2)
    p = Prog(maison); e, _ = p.attend(); p.fin()
    V("pont seul, sans passerelle : essayé à défaut", [c["ip"] for c in e["cartes"]] == ["192.168.77.10"], str(e["cartes"]))
    ip("-n", PC, "link", "add", "usb0", "type", "veth", "peer", "name", "usbb")
    for n in ("usb0", "usbb"): ip("-n", PC, "link", "set", n, "up")
    ip("-n", PC, "addr", "add", "192.168.90.10/24", "broadcast", "192.168.90.255", "dev", "usb0")
    p = Prog(maison); e, _ = p.attend(); p.fin()
    V("pont sans passerelle à côté d'une autre carte : écarté", [c["ip"] for c in e["cartes"]] == ["192.168.90.10"], str(e["cartes"]))
    ip("-n", PC, "route", "add", "default", "via", "192.168.77.254", "dev", "br-lan")
    p = Prog(maison); e, _ = p.attend(); p.fin()
    V("pont qui porte la passerelle : essayé", sorted(c["ip"] for c in e["cartes"]) == ["192.168.77.10", "192.168.90.10"]
      and "192.168.77.20" in [x["ip"] for x in e["stations"]], str(e["cartes"]))
    ip("-n", PC, "route", "del", "default"); ip("-n", PC, "route", "add", "default", "via", "10.8.0.1", "dev", "tun0")
    p = Prog(maison); e, _ = p.attend(); p.fin()
    V("VPN porteur de la passerelle : jamais essayé", "10.8.0.2" not in [c["ip"] for c in e["cartes"]], str(e["cartes"]))
    ip("-n", PC, "link", "del", "usb0"); ip("-n", PC, "link", "del", "br-lan"); ip("-n", PC, "link", "set", "eth0", "up")
    ip("-n", PC, "addr", "add", "192.168.77.10/24", "dev", "eth0")

    rien = subprocess.run(["make", "-n", "-B", "tout"], cwd=Path(__file__).resolve().parent.parent, capture_output=True, text=True,
                          env={"PATH": os.environ["PATH"]}).stdout
    V("make sans CC emploie gcc-14", any(l.startswith("gcc-14 ") for l in rien.splitlines()), rien[-200:])

    (maison / ".config/user-dirs.dirs").write_text('XDG_DESKTOP_DIR="$HOME/"\n')
    ip("-n", PC, "addr", "del", "192.168.77.10/24", "dev", "eth0"); ip("-n", PC, "addr", "add", "10.20.30.40/8", "dev", "eth0")
    ip("-n", LAN, "addr", "add", "10.20.30.50/8", "dev", "eth0")
    serveur(("10.20.30.50", 8080), station(b'"Grand"'))
    p = Prog(maison); e, _ = p.attend()
    V("très grand réseau réduit aux 256 voisines", e["total"] == 256 and e["cartes"][0]["reduite"] and [x["nom"] for x in e["stations"]] == ["Grand"], str(e))
    V("sans dossier Bureau : dit, rien d'écrit", p.geste("creer", "10.20.30.50") == {"r": "sans-bureau"})
    p.fin()
except Fini:
    pass
finally:
    for v in vraies: v.terminate(); v.wait()
    for n in (PC, LAN): subprocess.run(["ip", "netns", "del", n])
    shutil.rmtree(tmp, ignore_errors=True)
print(f"essai.py : {vus} vérifications, {faux} fausses")
sys.exit(bool(faux))

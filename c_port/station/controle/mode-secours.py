# SPDX-License-Identifier: AGPL-3.0-or-later
"""Station relancée avec des réglages refusés, ou dont le port de la page est pris : elle diffuse et la page
répare. Récepteur simulé, tout sur 127.0.0.1. Lancer par test-mode-secours (réseau isolé)."""
from base64 import b64encode
from contextlib import contextmanager
import hashlib
import http.client
import json
import os
from pathlib import Path
import shlex
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey


def trame(numero, taille):
    corps = bytes([0xD3, 0, taille, numero >> 4, (numero & 15) << 4]) + bytes(taille - 2)
    crc = 0
    for octet in corps:
        crc ^= octet << 16
        for _ in range(8):
            crc = (crc << 1) ^ (0x1864CFB if crc & 0x800000 else 0)
    return corps + crc.to_bytes(3, "big")


def recepteur(ecoute):
    def envoyer(c):
        with c:
            try:
                while True:
                    c.sendall(trame(1005, 19) + trame(1077, 60))
                    time.sleep(.5)
            except OSError:
                pass
    while True:
        try:
            c, _ = ecoute.accept()
        except OSError:
            return
        threading.Thread(target=envoyer, args=(c,), daemon=True).start()


def caster(ecoute, sources):
    """Accepte chaque source NTRIP, la compte et jette ce qu'elle envoie."""
    def source(c):
        with c:
            try:
                debut = c.recv(4096)
                if not debut.startswith((b"SOURCE", b"POST")):
                    return  # simple essai de liaison
                sources.append(c.getpeername())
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
        threading.Thread(target=source, args=(c,), daemon=True).start()


def empreinte(mdp):
    sel = bytes(range(16))
    return f"pbkdf2-sha256$100000${b64encode(sel).decode()}${b64encode(hashlib.pbkdf2_hmac('sha256', mdp.encode(), sel, 100000)).decode()}\n"


temoin = ""  # session ouverte (cookie)


def connexion(mdp, sur=None):
    global temoin
    h = http.client.HTTPConnection("127.0.0.1", sur or port, timeout=30)
    h.request("POST", "/api/login", json.dumps({"password": mdp}),
              {"content-type": "application/json", "origin": f"http://127.0.0.1:{sur or port}"})
    r = h.getresponse()
    r.read()
    h.close()
    temoin = (r.getheader("set-cookie") or "").split(";")[0]
    assert r.status == 200 and temoin, (r.status, journal.read_text(errors="replace")[-2000:])


def api(route, corps=None, sur=None, hote="127.0.0.1"):
    h = http.client.HTTPConnection(hote, sur or port, timeout=30)
    try:
        h.request("GET" if corps is None else "POST", "/api/" + route, None if corps is None else json.dumps(corps),
                  {"content-type": "application/json", "origin": f"http://127.0.0.1:{sur or port}"} | ({"cookie": temoin} if temoin else {}))
        r = h.getresponse()
        return r.status, json.loads(r.read())
    finally:
        h.close()


def attendre(condition, delai, quoi, p=None):
    fin = time.monotonic() + delai
    while True:
        try:
            v = condition()
            if v:
                return v
        except OSError:
            assert p is None or p.poll() is None, (quoi, p.returncode, journal.read_text(errors="replace")[-3000:])
        assert time.monotonic() < fin, (quoi, journal.read_text(errors="replace")[-3000:])
        time.sleep(.2)


@contextmanager
def station(code=0):
    """Un démarrage. `code` : code de sortie attendu ; 0, arrêtée ici."""
    with journal.open("wb") as sortie:
        p = subprocess.Popen([*prefixe, programme, "-c", cfg], cwd=rep, stdout=sortie, stderr=subprocess.STDOUT,
                             env=dict(PATH=os.environ["PATH"], HOME=str(rep), STATION_BASE_DIR=str(base)))
    try:
        yield p
        if not code:
            p.send_signal(signal.SIGTERM)
        assert p.wait(60) == code, (p.returncode, journal.read_text(errors="replace")[-3000:])
    finally:
        if p.poll() is None:
            p.kill()
            p.wait()


def prete(p):
    return attendre(lambda: api("status")[1], 90, "page ouverte", p)


def diffuse(p, sur=None):
    attendre(lambda: any(o["state"] == "listening" for o in api("status", sur=sur)[1]["pipelines"][0]["outputs"]), 30, "sortie", p)
    with socket.create_connection(("127.0.0.1", sortie_tcp), timeout=30) as s:
        s.settimeout(30)
        assert s.recv(1) == b"\xd3"


programme = Path(sys.argv[1]).resolve()
prefixe = shlex.split(sys.argv[2]) if len(sys.argv) > 2 else []
with tempfile.TemporaryDirectory() as dossier:
    rep, base = Path(dossier), Path(dossier) / "etat"
    base.mkdir(mode=0o700)
    cfg, journal = rep / "station.toml", rep / "journal"
    bonne = rep / ".station.toml.derniere-bonne"
    rx = socket.create_server(("127.0.0.1", 0))
    threading.Thread(target=recepteur, args=(rx,), daemon=True).start()
    port, sortie_tcp = 28080, 28101
    texte = f"""version = 1
[station]
name = "Essai"
[api]
listen = "127.0.0.1:{port}"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{rx.getsockname()[1]}"
[[pipeline.output]]
kind = "tcp_server"
listen = "127.0.0.1:{sortie_tcp}"
"""
    cfg.write_text(texte)
    cfg.chmod(0o600)
    with station() as p:
        assert "rescue" not in prete(p)
        diffuse(p)
        attendre(bonne.exists, 90, "dernière configuration bonne gardée", p)
        assert bonne.read_text() == texte and bonne.stat().st_mode & 0o777 == 0o600
    print("Démarrage normal : configuration gardée, rien à signaler.")

    # Chaque sorte de refus : la Station diffuse avec la dernière bonne et dit où est l'erreur.
    for nom, contenu, attendu in (
            ("syntaxe", texte.replace('name = "Essai"', 'name = "Essai'), ("syntaxe", 3, None)),
            ("réglage inconnu", texte.replace("[api]\n", "[api]\nport = 8080\n"), ("reglage", 5, "port")),
            ("valeurs", texte.replace("version = 1", "version = 2"), ("valeurs", None, None)),
            ("fichier vide", "", ("valeurs", None, None)),
            ("fichier absent", None, ("absent", None, None))):
        if contenu is None:
            cfg.unlink()
        else:
            cfg.write_text(contenu)
        with station() as p:
            c = prete(p)["rescue"]["config"]
            assert (c["mode"], (c["reason"], c["line"], c["key"])) == ("derniere_bonne", attendu), (nom, c)
            assert [x["name"] for x in c["copies"]] == ["derniere-bonne"] and c["copies"][0]["pipelines"] == 1, c
            diffuse(p)
            if nom == "syntaxe":
                attendre(lambda: any(a["key"] == "config" for a in api("monitor")[1]["alerts"]), 20, "alerte", p)
            # un réglage changé dans la page ne touche ni au fichier refusé ni à la copie
            code, r = api("settings/apply", {"change": {"op": "station_name", "name": "Autre"}})
            assert code == 422, (code, r)
        assert bonne.read_text() == texte and (cfg.read_text() == contenu if contenu is not None else not cfg.exists())
        print(f"{nom} : diffusion gardée, cause affichée, fichier intact.")

    # Antenne déplacée dans un fichier refusé : la chaîne concernée, et elle seule, ne diffuse plus.
    marque = rep / ".station.toml.quarantaine"
    sortie_b, sortie_c = 28102, 28103
    X = 4201000.0, 168000.0, 4780000.0

    def deux(a, b="ecef = [4202000.0, 168000.0, 4779000.0]", ant="", fin=""):
        chaine = lambda i, o, st, plus="": (
            f'[[pipeline]]\nid = "{i}"\n[[pipeline.input]]\nkind = "tcp"\naddress = "127.0.0.1:{rx.getsockname()[1]}"\n'
            f'[pipeline.station]\n{st}\n[[pipeline.output]]\nkind = "tcp_server"\nlisten = "127.0.0.1:{o}"\n{plus}')
        return (texte.split("[[pipeline]]")[0] + chaine("base", sortie_tcp, a + ("\n" + ant if ant else ""),
                                                        '[[pipeline.output]]\nkind = "file"\ndir = "brut"\n')
                + chaine("autre", sortie_b, b) +
                f'[[pipeline]]\nid = "suite"\n[[pipeline.input]]\nkind = "chain"\nid = "base"\n[[pipeline.output]]\n'
                f'kind = "tcp_server"\nlisten = "127.0.0.1:{sortie_c}"\n' + fin)

    def ecef(x=X[0]):
        return f"ecef = [{x}, {X[1]}, {X[2]}]"

    def recoit(o, delai=8):
        try:
            with socket.create_connection(("127.0.0.1", o), timeout=delai) as s:
                s.settimeout(delai)
                return s.recv(1) == b"\xd3"
        except OSError:
            return False

    def alerte(p):
        return attendre(lambda: [a for a in api("monitor")[1]["alerts"] if a["key"] == "config"], 20, "alerte", p)[0]

    def etat(p, quoi, taire=False, doute=False):
        c = prete(p)["rescue"]["config"]
        assert c["mode"] == "derniere_bonne" and [q["pipeline"] for q in c["quarantine"]] == (["base"] if taire else []), (quoi, c)
        assert c["position_unread"] is doute, (quoi, c)
        a = alerte(p)
        assert a["level"] == ("critical" if taire or doute else "warning") and ("en quarantaine" in a["message"]) is taire, (quoi, a)
        # La cloche et le panneau Alertes lisent les constats, pas la surveillance.
        if quoi in ("même position", "antenne déplacée"):
            d = attendre(lambda: [x for x in api("agents")[1]["diagnoses"] if x["class"] == "config.refusee"], 150, "constat", p)
            assert len(d) == 1 and d[0]["level"] == a["level"] and d[0]["cause"] == a["message"], (quoi, d)
        attendre(lambda: recoit(sortie_b), 40, "autre chaîne", p)
        if not taire:
            attendre(lambda: recoit(sortie_tcp) and recoit(sortie_c), 40, "chaîne", p)
        else:
            assert not recoit(sortie_tcp) and not recoit(sortie_c), (quoi, "la chaîne diffuse encore")
        return c

    def refuse(contenu):
        return contenu.replace("[api]\n", "[api]\nport = 1\n", 1)

    saine = deux(ecef())
    bonne.write_text(saine)
    for quoi, contenu, taire, doute in (
            ("même position", refuse(saine), False, False),
            ("arrondi", refuse(deux(ecef(X[0] + .009))), False, False),
            ("deux centimètres", refuse(deux(ecef(X[0] + .02))), True, False),
            ("antenne déplacée", refuse(deux(ecef(X[0] + 900))), True, False),
            ("antenne déplacée, écriture incorrecte", deux(ecef(X[0] + 900)).replace('name = "Essai"', 'name = "Essai'), True, False),
            ("antenne déplacée, valeur refusée", deux(ecef(X[0] + 900)).replace("version = 1", "version = 2"), True, False),
            ("sur plusieurs lignes", refuse(deux(f"ecef = [\n  {X[0] + 900}, # x\n  {X[1]},\n  {X[2]},\n]")), True, False),
            ("autre hauteur", refuse(deux(ecef(), ant="antenna_height_m = 1.5")), True, False),
            ("position illisible", refuse(deux("ecef = [42x, 1.0, 2.0]")), False, True),
            ("position effacée", refuse(deux("")), False, True),
            ("titre de chaîne abîmé", saine.replace('[[pipeline]]\nid = "autre"', '[[pipeline]\nid = "autre"'), False, True),
            ("fichier absent", None, False, True)):
        marque.unlink(missing_ok=True)
        if contenu is None:
            cfg.unlink()
        else:
            cfg.write_text(contenu)
        with station() as p:
            c = etat(p, quoi, taire, doute)
            if quoi == "antenne déplacée":
                q = c["quarantine"][0]
                assert abs(q["distance_m"] - 900) < .001 and q["old"]["ecef"][0] == X[0] and q["new"]["ecef"][0] == X[0] + 900, q
                taille = lambda: sum(f.stat().st_size for f in rep.glob("brut/**/*") if f.is_file())
                avant = taille()
                attendre(lambda: taille() > avant, 30, "enregistrement gardé", p)
        assert marque.exists() is taire, quoi
        print(f"{quoi} : {'quarantaine' if taire else 'diffusion gardée'}.")

    # La même position en géographique, calculée par la Station elle-même.
    cfg.write_text(refuse(deux(ecef(X[0] + 900))))
    with station() as p:
        llh = prete(p)["rescue"]["config"]["quarantine"][0]["old"]["llh"]
    marque.unlink()
    cfg.write_text(refuse(deux(f"llh = [{llh[0]:.9f}, {llh[1]:.9f}, {llh[2]:.4f}]")))
    with station() as p:
        etat(p, "géographique")

    # Une autre antenne ; les mêmes noms avec des espaces différents ne comptent pas.
    ant = lambda n: f'antenna = "{n}"'
    bonne.write_text(deux(ecef(), ant=ant("TRM59800.00     NONE")))
    for quoi, nom, taire in (("autre antenne", "LEIAR25.R4      NONE", True), ("même antenne", "TRM59800.00 NONE", False)):
        marque.unlink(missing_ok=True)
        cfg.write_text(refuse(deux(ecef(), ant=ant(nom))))
        with station() as p:
            etat(p, quoi, taire)
    bonne.write_text(saine)

    # Elle tient après un redémarrage, même si le fichier change ; elle se lève par une confirmation.
    marque.unlink(missing_ok=True)
    cfg.write_text(refuse(deux(ecef(X[0] + 900))))
    with station() as p:
        etat(p, "quarantaine", True)
    for contenu in (refuse(deux(ecef(X[0] + 900))), "[station\n", refuse(saine)):
        cfg.write_text(contenu)
        with station() as p:
            etat(p, "après un redémarrage", True, contenu == "[station\n")  # position de l'autre chaîne illisible
    cfg.write_text(refuse(deux(ecef(X[0] + 900))))
    with station(76) as p:
        prete(p)
        assert api("rescue/position", {"pipeline": "autre"})[0] == 409
        assert api("rescue/position", {"pipeline": "base"}) == (202, {"confirmed": True, "restart_in_s": 2})
    with station() as p:
        etat(p, "confirmée")
    # Une nouvelle position dans le fichier, toujours refusé : de nouveau en quarantaine, sans aide.
    with station(76) as p:
        prete(p)
        cfg.write_text(refuse(deux(ecef(X[0] + 500))))
    with station() as p:
        etat(p, "nouvelle position", True)
    # Fichier accepté : plus de quarantaine, la nouvelle position sort.
    with station(76) as p:
        prete(p)
        cfg.write_text(deux(ecef(X[0] + 500)))
    with station() as p:
        assert "rescue" not in prete(p)
        attendre(lambda: recoit(sortie_tcp) and recoit(sortie_c), 40, "chaîne", p)
    assert not marque.exists()
    bonne.write_text(texte)
    cfg.write_text(texte)
    print("Quarantaine : gardée après un redémarrage, levée par une confirmation ou un fichier accepté.")

    # Réparation depuis la page.
    cfg.write_text("[station\n")
    with station(76) as p:
        prete(p)
        assert api("rescue", {"copy": "../ailleurs"})[0] == 409
        assert api("rescue", {"copy": "derniere-bonne"}) == (202, {"restored": True, "restart_in_s": 2})
    assert cfg.read_text() == texte and cfg.stat().st_mode & 0o777 == 0o600
    assert [f.read_text() for f in rep.glob("station.toml.refusee-*")] == ["[station\n"]
    with station() as p:
        assert "rescue" not in prete(p)
        assert api("rescue", {"copy": "derniere-bonne"})[0] == 409
        diffuse(p)
    print("Copie remise depuis la page, fichier refusé gardé.")

    # Fichier corrigé à la main : relu sans aide.
    cfg.write_text("[station\n")
    with station(76) as p:
        prete(p)
        cfg.write_text(texte)
    print("Fichier corrigé à la main : repris tout seul.")

    # Aucune copie : la page seule, à l'adresse du fichier refusé.
    bonne.unlink()
    cfg.write_text(texte.replace("version = 1", "version = 2"))
    with station(76) as p:
        s = prete(p)
        assert s["rescue"]["config"]["mode"] == "reparation" and s["pipelines"] == [] and not s["rescue"]["config"]["copies"], s
        ancienne = rep / "station.toml.avant-reglage-20260101T000000Z-essai"
        ancienne.write_text(texte)
        ancienne.chmod(0o600)
        assert not bonne.exists()
        assert api("rescue", {"copy": ancienne.name})[0] == 202
    assert cfg.read_text() == texte
    ancienne.unlink()
    recus, hook = [], socket.create_server(("127.0.0.1", 0))

    def recevoir():
        while True:
            try:
                c, _ = hook.accept()
            except OSError:
                return
            with c:
                c.settimeout(5)
                b = b""
                try:
                    while b"\r\n\r\n" not in b or len(b.split(b"\r\n\r\n", 1)[1]) < int(
                            b.lower().split(b"content-length:", 1)[1].split(b"\r\n", 1)[0]):
                        b += c.recv(65536)
                    c.sendall(b"HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
                except (OSError, IndexError):
                    pass
                recus.append(b.decode(errors="replace"))
    threading.Thread(target=recevoir, daemon=True).start()
    cfg.write_text(texte.replace("version = 1", "version = 2") +
                   f'[notify]\nwebhook = "http://127.0.0.1:{hook.getsockname()[1]}/avis"\nquiet_s = 0\n')
    with station() as p:
        assert prete(p)["rescue"]["config"]["mode"] == "reparation"
        attendre(lambda: any("rien n'est diffus" in x for x in recus), 90, "alerte reçue", p)
    hook.close()
    cfg.write_text(texte)
    print("Page de réparation : l'alerte part par les canaux du fichier refusé.")
    print("Sans copie automatique : page de réparation, puis ancienne copie remise.")

    # Une version à l'essai rend la main au lanceur au lieu de tourner avec une autre configuration.
    if not prefixe:
        (base / "bin").mkdir(mode=0o700)
        essai = base / "bin/pending.json"
        essai.write_text(json.dumps({"version": "9.9.9", "update_id": 1, "attempts": 1,
                                     "sha256": hashlib.sha256(programme.read_bytes()).hexdigest()}))
        essai.chmod(0o600)
        cfg.write_text("[station\n")
        with station(1):
            pass
        essai.unlink()
        cfg.write_text(texte)
        print("Mise à jour à l'essai : retour arrière laissé au lanceur.")

    # Horloge repartie avant une date des réglages : la configuration déjà acceptée le reste.
    vieille, neuve = (Ed25519PrivateKey.from_private_bytes(bytes([k]) * 32) for k in (1, 2))
    cles = ["ed25519:" + b64encode(c.public_key().public_bytes_raw()).decode() for c in (vieille, neuve)]
    acte = {"kind": "rtkc-update-key-rotation", "hub_instance_id": "essai", "seq": 1, "old_key": cles[0], "new_key": cles[1],
            "rotated_at_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(time.time() + 3600))}
    clair = json.dumps(acte, sort_keys=True, separators=(",", ":")).encode()
    signe = ["ed25519:" + b64encode(c.sign(clair)).decode() for c in (vieille, neuve)]
    historique = json.dumps({"schema": 1, "endpoint": "http://127.0.0.1:9", "anchor": cles[0], "seq": 1,
                             "chain": [{"statement": acte, "signature_old": signe[0], "signature_new": signe[1]}]})
    (rep / "jeton").write_text("st1.essai.local\n")
    (rep / "jeton").chmod(0o600)
    date = texte + f"""[[hub]]
url = "http://127.0.0.1:9"
token_file = "jeton"
pipeline = "base"
update_signing_key = "{cles[1]}"
update_key_history = '{historique}'
"""
    bonne.write_text(texte)
    bonne.chmod(0o600)
    cfg.write_text(date)
    with station() as p:
        c = prete(p)["rescue"]["config"]
        assert (c["mode"], c["reason"]) == ("derniere_bonne", "valeurs") and "date future" in c["detail"], c
    bonne.write_text(date)
    os.utime(bonne, (time.time() + 7200,) * 2)  # elle a démarré ainsi deux heures plus tard
    with station() as p:
        assert "rescue" not in prete(p)
        diffuse(p)
    cfg.write_text(texte)
    print("Horloge en retard : configuration déjà acceptée reprise telle quelle.")

    # Enregistrement arrêté sans redémarrage : la dernière configuration bonne le garde arrêté.
    cfg.write_text(texte + '[[pipeline.output]]\nkind = "rinex"\ndir = "rinex"\nversion = "3.04"\n')
    bonne.write_text(cfg.read_text())
    with station() as p:
        prete(p)
        code, r = api("settings/apply", {"change": {"op": "output_enable", "pipeline": "base", "index": 1, "enabled": False}})
        assert code == 200 and r["restart_in_s"] == 0, (code, r)
        assert "enabled = false" in cfg.read_text() and bonne.read_text() == cfg.read_text()
    bonne.write_text(texte)
    cfg.write_text(texte)
    print("Enregistrement arrêté : la dernière configuration bonne suit.")

    # Port de la page déjà pris.
    occupe = socket.create_server(("127.0.0.1", port))
    with station() as p:
        s = attendre(lambda: api("status", sur=port + 1)[1], 90, "page sur le port suivant", p)
        assert s["rescue"] == {"page": {"asked": f"127.0.0.1:{port}", "open": f"127.0.0.1:{port + 1}",
                                       "cause": "port_pris"}}, s["rescue"]
        diffuse(p, port + 1)
        a = attendre(lambda: [a for a in api("monitor", sur=port + 1)[1]["alerts"] if a["key"] == "page"], 20, "alerte", p)
        assert "un autre programme utilise déjà ce port" in a[0]["message"], a
        occupe.close()
        attendre(lambda: "rescue" not in api("status")[1], 30, "adresse demandée reprise", p)
    print("Port pris : diffusion gardée, page ouverte à côté, puis à sa place.")

    # Une seule Station par configuration.
    sources, ecoute = [], socket.create_server(("127.0.0.1", 0))
    threading.Thread(target=caster, args=(ecoute, sources), daemon=True).start()
    cfg.write_text(texte + f"""[[pipeline.output]]
kind = "ntrip"
host = "127.0.0.1"
port = {ecoute.getsockname()[1]}
mountpoint = "ESSAI"
password_env = "PATH"
""")
    with station() as p:
        attendre(lambda: api("status")[1]["pipelines"][0]["outputs"][1]["state"] == "connected", 90, "caster", p)
        lien = rep / "lien.toml"
        lien.symlink_to(cfg)
        # Une Station occupée, avec des demandes en attente, reste reconnue.
        garde = [x.split()[-1] for x in Path("/proc/self/net/unix").read_text().splitlines() if "@rtkc-station-" in x][0]
        p.send_signal(signal.SIGSTOP)
        attente = [socket.socket(socket.AF_UNIX) for _ in range(40)]
        for x in attente:
            x.setblocking(False)
            x.connect_ex(garde.replace("@", "\0"))
        for chemin in (cfg, Path("station.toml"), lien):
            q = subprocess.run([*prefixe, programme, "-c", chemin], cwd=rep, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                               timeout=60, env=dict(PATH=os.environ["PATH"], HOME=str(rep), STATION_BASE_DIR=str(rep / "autre")))
            assert q.returncode == 1 and "déjà en marche" in q.stdout.decode(), (q.returncode, q.stdout.decode()[-3000:])
        p.send_signal(signal.SIGCONT)
        for x in attente:
            x.close()
        lien.unlink()
        assert len(sources) == 1, sources
        diffuse(p)
        p.kill()  # comme une coupure : la suivante démarre tout de suite
        p.wait()
        with station() as p2:
            attendre(lambda: len(sources) == 2, 90, "caster", p2)
        p.returncode = 0
    ecoute.close()
    print("Deuxième programme sur la même configuration : refusé, une seule source.")

    # Réglages de la page impossibles à lire : elle reste sur la machine.
    def sur_la_machine(quoi, mdp=None):
        global temoin
        temoin = ""
        with station() as p:
            s = attendre(lambda: api("status", sur=8080)[1], 90, "page sur la machine", p)
            if mdp:  # le mot de passe trouvé à sa place reste demandé, même sur la machine
                assert "rescue" not in s and api("rescue", {"copy": "derniere-bonne"}, sur=8080)[0] == 401, (quoi, s)
                connexion(mdp, 8080)
                s = api("status", sur=8080)[1]
            assert s["rescue"]["config"]["mode"] == "reparation" and s["pipelines"] == [], (quoi, s)
            for adresse in (port, 8080):
                try:
                    api("status", sur=adresse, hote="127.0.0.2")
                except ConnectionRefusedError:
                    continue
                raise AssertionError((quoi, adresse, "la page répond hors de 127.0.0.1"))
            assert "ssh -L 8080:127.0.0.1:8080" in journal.read_text(errors="replace"), (quoi, "marche à suivre absente du journal")

    bonne.unlink()
    ancienne.unlink(missing_ok=True)
    for f in rep.glob("station.toml.*"):
        f.unlink()
    ouvert = texte.replace(f"127.0.0.1:{port}", f"0.0.0.0:{port}")
    for quoi, contenu in (("fichier illisible", ouvert.encode() + b"# \xff\n"), ("fichier vide", b""),
                          ("fichier coupé", b"version = 1\n[stat")):
        cfg.write_bytes(contenu)
        sur_la_machine(quoi)
    protege = ouvert.replace("[api]\n", '[api]\nuser = "essai"\n')
    secret = rep / "secrets/ui-password"
    for quoi, contenu in (("titre abîmé", protege.replace("[api]", "[apj]")),
                          ("réglage abîmé", protege.replace("user =", "[ser =").replace(f'listen = "0.0.0.0:{port}"\n', "").replace(
                              "[api]\n", f'[api]\nlisten = "0.0.0.0:{port}"\n')),
                          ("fichier du mot de passe absent", protege.replace("version = 1", "version = 2"))):
        cfg.write_text(contenu)
        sur_la_machine(quoi)
    secret.parent.mkdir(mode=0o700, exist_ok=True)
    secret.write_text(empreinte("essai-local-1"))
    secret.chmod(0o600)
    # Table [api] perdue, abîmée ou sans adresse, avec ou sans mot de passe : jamais l'adresse d'origine.
    ligne = f'listen = "0.0.0.0:{port}"\n'
    for quoi, contenu in (("titre effacé", protege.replace("[api]\n", "")),
                          ("titre effacé, sans mot de passe", ouvert.replace("[api]\n", "")),
                          ("titre en commentaire", protege.replace("[api]", "# [api]")),
                          ("table en commentaire", protege.replace("[api]", "# [api]").replace("user =", "# user =").replace(
                              "listen = \"0.0.0.0", "# listen = \"0.0.0.0", 1).replace("version = 1", "version = 2")),
                          ("autre titre", protege.replace("[api]", "[snmp]")),
                          ("table absente", ouvert.replace("[api]\n" + ligne, "").replace("version = 1", "version = 2")),
                          ("adresse effacée", protege.replace(ligne, "", 1).replace("version = 1", "version = 2")),
                          ("compte effacé, mot de passe présent", ouvert.replace("version = 1", "version = 2"))):
        cfg.write_text(contenu)
        sur_la_machine(quoi, "essai-local-1")
    # Une copie ancienne ne dit pas à qui la page pouvait s'ouvrir.
    cfg.unlink()
    for contenu in (ouvert, protege):
        ancienne.write_text(contenu)
        ancienne.chmod(0o600)
        sur_la_machine("fichier absent, copie ancienne", "essai-local-1")
    temoin = ""

    def protegee(quoi):
        with station() as p:
            attendre(lambda: api("vigie", hote="127.0.0.2"), 90, "page ouverte", p)
            assert api("settings", hote="127.0.0.2")[0] == 401
            for route, corps in (("rescue", {"copy": "derniere-bonne"}), ("rescue/position", {"pipeline": "base"})):
                assert api(route, corps)[0] == 401, route
            assert quoi in journal.read_text(errors="replace"), quoi

    # Table lue dans un fichier refusé : adresse et mot de passe gardés, avec ou sans dernière bonne.
    cfg.write_text(protege.replace("version = 1", "version = 2"))
    protegee("aucune configuration utilisable")
    bonne.write_text(ouvert)
    bonne.chmod(0o600)
    protegee("démarrage avec la dernière configuration bonne")
    cfg.write_text(texte.replace("version = 1", "version = 2"))
    with station() as p:
        prete(p)
        connexion("essai-local-1")
        assert api("status")[1]["rescue"]["config"]["mode"] == "derniere_bonne"
        try:
            api("status", hote="127.0.0.2")
        except ConnectionRefusedError:
            pass
        else:
            raise AssertionError("la page répond hors de 127.0.0.1")
    print("Page de réparation : jamais plus ouverte que le réglage, ni sans son mot de passe.")
    rx.close()

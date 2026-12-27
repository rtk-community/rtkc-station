# SPDX-License-Identifier: AGPL-3.0-or-later
"""Station en service, sans matériel. Utiliser test-detection-service (réseau isolé)."""
from contextlib import ExitStack, contextmanager
import errno
import termios
import gzip
import http.client
import json
import os
from pathlib import Path
import pty
import re
import select
import shlex
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import tomllib
import tty
from urllib.parse import urlencode


def msm7(utc):
    """RTCM 1077 construit ici, station 7, satellite G05, signal L1 C/A."""
    tow = ((utc - 315964800 + 18) % 604800) * 1000
    bits = n = 0
    for v, taille in ((1077, 12), (7, 12), (tow, 30), (0, 19), (1 << 59, 64),
                      (1 << 30, 32), (1, 1), (70, 8), (0, 4), (100, 10), (0, 14),
                      (1, 20), (1, 24), (1023, 10), (0, 1), (45 * 16, 10), (0, 15)):
        bits = (bits << taille) | v
        n += taille
    corps = (bits << (-n % 8)).to_bytes((n + 7) // 8, "big")
    paquet = b"\xd3" + len(corps).to_bytes(2, "big") + corps
    crc = 0
    for octet in paquet:
        crc ^= octet << 16
        for _ in range(8):
            crc = (crc << 1) ^ (0x1864CFB if crc & 0x800000 else 0)
    return paquet + crc.to_bytes(3, "big")


def terminal(nom, alias=None, lecteur=False):
    maitre, esclave = pty.openpty()
    pile.callback(os.close, maitre)
    tty.setraw(esclave)
    os.set_blocking(maitre, False)
    chemin = ident / nom
    cible = os.ttyname(esclave)
    if alias:
        (dev / alias).symlink_to(cible)
        chemin.symlink_to("../../" + alias)
    else:
        chemin.symlink_to(cible)
    if lecteur:
        pile.callback(os.close, esclave)
        t = termios.tcgetattr(esclave)
        t[4] = t[5] = termios.B460800
        termios.tcsetattr(esclave, termios.TCSANOW, t)
        lecteurs[chemin] = (esclave, termios.tcgetattr(esclave))
    else:
        os.close(esclave)
    ports[chemin] = (maitre, cible)
    return chemin


def silence():
    prets, _, _ = select.select([caster, *(m for m, _ in ports.values())], [], [], 0)
    assert caster not in prets, "connexion au caster factice"
    for fd in prets:
        try:
            octets = os.read(fd, 4096)
        except OSError as e:
            if e.errno != errno.EIO:
                raise
        else:
            assert not octets, ("octets écrits sur un port", fd, octets[:20])
    for fd, avant in lecteurs.values():
        assert termios.tcgetattr(fd) == avant, "port d'un autre programme modifié"


def api(route):
    h = http.client.HTTPConnection("127.0.0.1", port, timeout=40)
    try:
        h.request("GET", "/api/" + route)
        r = h.getresponse()
        corps = r.read()
        assert r.status == 200, (route, r.status, corps[:200])
        return json.loads(corps)
    finally:
        h.close()


def verifier_trace(trace, port_ecoute):
    lignes = trace.read_text(errors="replace").splitlines()
    for ligne in lignes:
        assert not ("connect(" in ligne and "htons(2101)" in ligne), ligne
        for chemin, (_, cible) in ports.items():
            if chemin in exclus and "openat(" in ligne:
                assert f'"{chemin}"' not in ligne and f'"{cible}"' not in ligne, ligne
            if chemin != port_ecoute and "openat(" in ligne and f'"{cible}"' in ligne:
                assert "O_RDONLY" not in ligne, ligne
            assert not re.search(r"\b(?:write|writev|pwrite64)\(\d+<" + re.escape(cible) + r"[<>]", ligne), ligne
    cible = ports[port_ecoute][1]
    ouvertures = [l for l in lignes if "openat(" in l and f'"{cible}"' in l]
    assert len(ouvertures) == 1 and "O_RDONLY" in ouvertures[0], ouvertures
    operations = [l for l in lignes if f"<{cible}<" in l or f"<{cible}>" in l]
    verrou = next(i for i, l in enumerate(operations) if "flock(" in l and "LOCK_EX|LOCK_NB" in l)
    exclusif = next(i for i, l in enumerate(operations) if "TIOCEXCL" in l)
    vitesse = next(i for i, l in enumerate(operations) if "TCSETS" in l)
    assert verrou < exclusif < vitesse, operations


@contextmanager
def station(numero, port_ecoute):
    trace = rep / f"trace-{numero}"
    journal = rep / f"sortie-{numero}"
    # LeakSanitizer ne peut pas fonctionner sous ptrace.
    cmd = prefixe[:]
    if not cmd and "san" not in programme.parent.name and shutil.which("strace"):
        cmd = ["strace", "-f", "-qq", "-I", "3", "-yy", "-s", "512", "-o", str(trace),
               "-e", "trace=openat,write,writev,pwrite64,flock,ioctl,connect"]
    with journal.open("wb") as sortie:
        p = subprocess.Popen([*cmd, programme, "-c", cfg], cwd=rep, stdout=sortie,
                             stderr=subprocess.STDOUT, env=env, start_new_session=True)
        try:
            fin = time.monotonic() + 90
            while True:
                try:
                    api("status")
                    break
                except ConnectionRefusedError:
                    if p.poll() is not None or time.monotonic() > fin:
                        raise
                    time.sleep(.1)
            yield p
        except BaseException:
            print(journal.read_text(errors="replace")[-3000:], file=sys.stderr)
            raise
        finally:
            if p.poll() is None:
                os.killpg(p.pid, signal.SIGTERM)
                try:
                    p.wait(timeout=60)
                except subprocess.TimeoutExpired:
                    os.killpg(p.pid, signal.SIGKILL)
                    p.wait()
                    raise
    if p.returncode != (76 if numero == 1 else 0):
        raise AssertionError((p.returncode, journal.read_text(errors="replace")[-3000:]))
    silence()
    if trace.exists():
        verifier_trace(trace, port_ecoute)
        print(f"Passage {numero} vérifié par strace, aucune tentative vers 2101.")
    else:
        print(f"Passage {numero} sans strace, vérification des octets et connexions reçus uniquement.")


def detection(chemin, etat):
    fin = time.monotonic() + 60
    ecoute = False
    while time.monotonic() < fin:
        silence()
        liste = api("vigie")["detectes"]
        if liste:
            for occupe in (x for x in liste if Path(x["path"]) in lecteurs and x["state"] != "probing"):
                assert occupe["state"] == "error", occupe
                if etat == "added":
                    assert occupe["reason"] == "busy", occupe
                else:
                    # Hors premier démarrage, le motif public est dans le message.
                    assert str(lecteur) in occupe["message"] and os.strerror(errno.EBUSY) in occupe["message"], occupe
            autres = [x for x in liste if Path(x["path"]) not in lecteurs]
            if not autres:
                time.sleep(.1)
                continue
            d, = autres
            assert d["path"] == str(chemin), d
            if d["state"] == etat:
                assert ecoute and d["observations"] and d["format"] == "rtcm" and d["baud"] == 115200, d
                if etat == "added":
                    assert d["chain"] == "base" and d["reason"] is None, d
                return
            assert d["state"] == "probing", d
            ecoute = True
            paquet = msm7(int(time.time()))
            assert os.write(ports[chemin][0], paquet) == len(paquet)
        time.sleep(.2)
    raise AssertionError((etat, liste))


def journees(dossier):
    # Reprise de périodes closes. Aucun déplacement de l'horloge de la machine.
    minuit = int(time.time()) // 86400 * 86400
    attendues = {}
    for recul, compte in ((1, 2880), (2, 2735)):
        debut = minuit - recul * 86400
        jour = time.strftime("%Y%m%d", time.gmtime(debut))
        attendues[jour] = compte
        (dossier / jour).mkdir(parents=True, exist_ok=True)
        with (dossier / jour / f".spool-{debut}.rtcm").open("wb") as f:
            for i in range(2880):
                if not 1000 <= i < 1000 + (2880 - compte):
                    f.write(msm7(debut + 12 + i * 30))
    return attendues


def controle(dossier, attendues):
    fin = time.monotonic() + 90
    while True:
        r, = api("records")["recordings"]
        assert (r["pipeline"], r["index"], r["kind"]) == ("base", 0, "rinex"), r
        obs = {j["day"]: f for j in r["days"] for f in j["files"] if "_MO." in f["name"]}
        if attendues.keys() <= obs.keys():
            break
        assert time.monotonic() < fin, r
        time.sleep(.25)
    for jour, compte in attendues.items():
        f = obs[jour]
        assert f["name"].endswith("_01D_30S_MO.rnx.gz"), f
        assert (f["epochs"], f["expected_epochs"], f["complete"]) == (compte, 2880, compte >= 2736), f
        query = urlencode(dict(pipeline="base", index=0, path=jour + "/" + f["name"]))
        qc = api("records/check?" + query)
        assert (qc["version"], qc["epochs"], qc["interval_s"]) == ("3.04", compte, 30), qc
        with gzip.open(dossier / jour / f["name"], "rt", encoding="ascii") as texte:
            xyz = next(l for l in texte if "APPROX POSITION XYZ" in l)
            assert list(map(float, xyz[:42].split())) == [0, 0, 0], xyz
            assert sum(l.startswith("> ") for l in texte) == compte
        print(jour, compte, "époques vérifiées dans le fichier, l'inventaire et le contrôle RINEX.")


def reglages():
    journal = rep / "reglages.jsonl"
    assert len(journal.read_bytes().splitlines()) == 1
    return tuple((f.read_bytes(), f.stat().st_mtime_ns) for f in (cfg, journal))


if {n for i, n in socket.if_nameindex()} != {"lo"}:
    sys.exit("Réseau isolé requis. Lancer make test-detection-service.")
programme = Path(sys.argv[1]).resolve()
prefixe = shlex.split(sys.argv[2]) if len(sys.argv) > 2 else []
with tempfile.TemporaryDirectory() as dossier, ExitStack() as pile:
    rep = Path(dossier)
    cfg = rep / "station.toml"
    dev = rep / "dev"
    ident = dev / "serial/by-id"
    chemins = dev / "serial/by-path"
    classe = rep / "sys/class/tty"
    for chemin in (ident, chemins, classe / "console", classe / "ttyUSB7/device"):
        chemin.mkdir(parents=True)
    (classe / "console/active").write_text("tty0 ttyAMA0\n")
    (classe / "ttyUSB7/device/driver").symlink_to("option")
    ports, lecteurs = {}, {}
    exclus = {terminal("usb-console", "ttyAMA0"), terminal("usb-modem", "ttyUSB7"),
              terminal("usb-bluetooth", "rfcomm0")}
    lecteur = terminal("usb-FTDI_00-if00", lecteur=True)
    exclus.add(lecteur)
    a = terminal("usb-u-blox_simule_A-if00")
    caster = pile.enter_context(socket.socket())
    caster.bind(("127.0.0.1", 2101))
    caster.listen()
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    env = dict(PATH=os.environ["PATH"], HOME=dossier, STATION_LISTEN=f"127.0.0.1:{port}",
               STATION_DEV_DIR=str(dev), STATION_SYS_DIR=str(rep / "sys"), STATION_BASE_DIR=dossier,
               STATION_SERIAL_BY_ID=str(ident), STATION_SERIAL_BY_PATH=str(chemins),
               STATION_SERIAL_PATH=str(dev / "serie"), ST_HORLOGE_ETAT="synchro")
    with station(1, a) as service:
        assert api("settings")["pipelines"] == []
        assert api("vigie")["demarrage"] == {"masque": False}
        detection(a, "added")
        assert service.wait(timeout=60) == 76

    conf = tomllib.loads(cfg.read_text(encoding="utf-8"))
    assert conf["station"]["auto_receivers"] is True and not conf.get("hub")
    chaine, = conf["pipeline"]
    assert chaine["id"] == "base" and "station" not in chaine and chaine.get("enabled", True)
    entree, = chaine["input"]
    assert (entree["kind"], entree["device"], entree["baud"]) == ("serial", str(a), 115200), entree
    sortie, = chaine["output"]
    assert (sortie["kind"], sortie["dir"], sortie["version"]) == ("rinex", "enregistrements/base", "3.04"), sortie
    assert (sortie["period"], sortie["interval_s"], sortie["keep_days"]) == ("daily", 30, 30), sortie
    assert sortie.get("gzip", True) and not sortie.get("hatanaka") and not sortie.get("push"), sortie
    avant = reglages()
    destination = rep / sortie["dir"]
    attendues = journees(destination)
    b = terminal("usb-u-blox_simule_B-if00")
    with station(2, b) as service:
        detection(b, "to_configure")
        controle(destination, attendues)
        # Journée ouverte, à la cadence GPS de 30 s. La lecture de la vigie ne
        # publie rien et ne confond pas cette période avec celles de la veille.
        assert api("vigie")["recording_days"] == []
        debut = int(time.time()) // 86400 * 86400
        trames = b"".join(msm7(debut + 12 + j * 30) for j in range(4))
        assert os.write(ports[a][0], trames) == len(trames)
        fin = time.monotonic() + 15
        while not (jours := api("vigie")["recording_days"]):
            assert time.monotonic() < fin, "journée ouverte absente"
            time.sleep(.1)
        jour, = jours
        assert (jour["pipeline"], jour["index"], jour["start_ms"]) == ("base", 0, debut * 1000), jour
        assert 1 <= jour["epochs"] <= 4, jour
        courant = destination / time.strftime("%Y%m%d", time.gmtime(debut))
        assert any(courant.glob(".spool-*.rtcm"))
        assert not list(courant.glob("*_MO.rnx*"))
        time.sleep(3)  # dépasser le délai de relance de l'ajout automatique
        assert service.poll() is None
        assert len(api("settings")["pipelines"]) == 1
        assert reglages() == avant
    assert reglages() == avant
    print("Deux démarrages, une seule création de base, aucune réécriture, aucun octet reçu.")

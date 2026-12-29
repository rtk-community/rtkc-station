# SPDX-License-Identifier: AGPL-3.0-or-later
"""Après une mise à jour, le mot de passe est demandé en local comme avant.

La 1.0.0-rc.1 et la 1.0.0-rc.2 demandaient toujours le mot de passe et n'écrivaient pas
acces-local.json : le dossier d'une telle Station est préparé ici, puis la vraie Station démarre
dessus par chaque voie de mise à jour (bouton, install.sh ou mettre-a-jour.sh, conteneur). Tout se
passe dans un espace réseau privé (unshare -rn), sans sortie.
"""
import base64
import hashlib
import http.client
import json
import os
from pathlib import Path
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from contextlib import contextmanager

programme = Path(sys.argv[1]).resolve()
prefixe = shlex.split(sys.argv[2]) if len(sys.argv) > 2 else []
if prefixe:
    prefixe[0] = shutil.which(prefixe[0]) or prefixe[0]
LANCEUR = Path(__file__).resolve().parents[3] / "deploy/station/station-launcher.sh"
STATION, APPAREIL, PORT = "192.168.50.1", "192.168.50.70", 18081
MDP, AUTRE_MDP = "essai-local-2026", "essai-change-2026"
REGLAGES = f"""version = 1
[station]
name = "Essai"
[api]
listen = "0.0.0.0:{PORT}"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:9"
"""


def reseau():
    for commande in ("link add lan0 type veth peer name lan1", "link set lan0 up", "link set lan1 up",
                     f"addr add {STATION}/24 dev lan0",
                     # Adresse d'un visiteur, tenue par cette machine sans être celle d'une interface.
                     "route add local 192.168.50.64/26 dev lo"):
        subprocess.run(["ip", *commande.split()], check=True)


def appel(route, corps=None, cookie=None, code=200):
    h = http.client.HTTPConnection(STATION, PORT, timeout=60, source_address=(APPAREIL, 0))
    entetes = {"Cookie": cookie} if cookie else {}
    if corps is not None:
        entetes["Content-Type"] = "application/json"
        corps = json.dumps(corps)
    try:
        h.request("GET" if corps is None else "POST", route, corps, entetes)
        r = h.getresponse()
        texte = r.read()
        assert r.status == code, (route, r.status, texte[:300])
        return json.loads(texte) if texte[:1] in b"{[" else texte, (r.getheader("Set-Cookie") or "").split(";")[0]
    finally:
        h.close()


def empreinte(mdp):
    sel = b"sel-de-l-essai-1"
    h = hashlib.pbkdf2_hmac("sha256", mdp.encode(), sel, 100000)
    return f"pbkdf2-sha256$100000${base64.b64encode(sel).decode()}${base64.b64encode(h).decode()}\n"


def avant(racine, nom, mdp=MDP, reglages=REGLAGES):
    """Dossier laissé par la 1.0.0-rc.2 : réglages et, s'il est choisi, mot de passe."""
    d = racine / nom
    (d / "secrets").mkdir(parents=True, mode=0o700)
    if reglages:
        (d / "station.toml").write_text(reglages)
    if mdp:
        (d / "secrets/ui-password").write_text(empreinte(mdp))
        (d / "secrets/ui-password").chmod(0o600)
    return d


def commande(d, voie):
    if voie == "directe":
        return [*prefixe, programme]
    if voie == "bouton":
        # Version posée par le bouton : <dossier>/bin/current, choisie par le lanceur.
        neuve = d / "bin/9.9.9"
        if not neuve.exists():
            neuve.mkdir(parents=True)
            shutil.copy(programme, neuve / "rtkc-station")
            (d / "bin/current").symlink_to("9.9.9")
            # Le programme installé n'a pas changé.
            (d / "bin/installed.sha256").write_text(hashlib.sha256(programme.read_bytes()).hexdigest() + "\n")
    return ["bash", LANCEUR, programme]


@contextmanager
def service(d, voie="directe"):
    vide = d.parent / "materiel-simule"
    vide.mkdir(exist_ok=True)
    env = dict(PATH=os.environ["PATH"], HOME=str(d), STATION_LISTEN=f"0.0.0.0:{PORT}", STATION_BASE_DIR=str(d),
               STATION_CONFIG=str(d / "station.toml"))
    for nom in ("DEV_DIR", "SYS_DIR", "SERIAL_BY_ID", "SERIAL_BY_PATH"):
        env["STATION_" + nom] = str(vide)
    if voie == "conteneur":
        env["KUBERNETES_SERVICE_HOST"] = "192.0.2.9"
    env |= {n: os.environ[n] for n in ("ASAN_OPTIONS", "UBSAN_OPTIONS") if n in os.environ}
    journal = d / "journal"
    with journal.open("ab") as sortie:
        p = subprocess.Popen(commande(d, voie), cwd=d, stdout=sortie, stderr=subprocess.STDOUT, env=env,
                             start_new_session=True)
        try:
            fin = time.monotonic() + 90
            while True:
                try:
                    appel("/api/login")
                    break
                except ConnectionRefusedError:
                    assert p.poll() is None and time.monotonic() < fin, journal.read_text(errors="replace")[-3000:]
                    time.sleep(.05)
            if voie == "bouton":
                assert "9.9.9" in os.readlink(f"/proc/{p.pid}/exe"), "version posée par le bouton non lancée"
            yield
        finally:
            if p.poll() is None:
                os.killpg(p.pid, signal.SIGTERM)
                p.wait(timeout=60)
            assert p.returncode in (0, 76), (p.returncode, journal.read_text(errors="replace")[-3000:])


def local(libre, voie="directe"):
    """La page est ouverte sans connexion, ou demande le mot de passe (règle commune à tous les réglages)."""
    j, _ = appel("/api/login")
    assert j["local_access"] is libre and j["logged_in"] is libre, (voie, j)
    r, _ = appel("/api/vigie/mots-de-passe", code=200 if libre else 401)
    assert libre or r["code"] == "login_required", (voie, r)
    return j


def entrer(mdp=MDP):
    return appel("/api/login", {"password": mdp})[1]


def depuis_la_machine(d, reglages):
    """Mot de passe remplacé par la commande de la machine (saisie vide : il est tiré au hasard)."""
    env = {"PATH": "/nonexistent", "HOME": str(d)} | {n: os.environ[n] for n in ("ASAN_OPTIONS", "UBSAN_OPTIONS") if n in os.environ}
    p = subprocess.run([*prefixe, programme, "--reset-password", "-c", reglages], cwd=d, stdin=subprocess.DEVNULL,
                       capture_output=True, env=env)
    assert p.returncode == 0, p.stderr.decode(errors="replace")[-3000:]


def protegee(racine):
    for voie in ("directe", "bouton", "installation", "conteneur"):
        d = avant(racine, "protegee-" + voie)
        reglages = (d / "station.toml").read_bytes()
        for _ in range(2):  # et après un redémarrage
            with service(d, voie):
                assert local(False, voie)["local_password"], voie
                appel("/api/vigie/mots-de-passe", cookie=entrer())
        assert (d / "station.toml").read_bytes() == reglages, voie
    print("Station protégée : mot de passe toujours demandé par les quatre voies", flush=True)


def changement_de_mot_de_passe(racine):
    d = avant(racine, "change")
    with service(d):
        appel("/api/settings/apply", {"change": {"op": "ui_password_set", "password": AUTRE_MDP, "current": MDP}},
              cookie=entrer())
    with service(d):
        assert local(False)["local_password"]
        entrer(AUTRE_MDP)
    depuis_la_machine(d, d / "station.toml")
    with service(d):
        assert local(False)["local_password"]
    print("mot de passe changé ou oublié : la règle reste", flush=True)


def choix_suivi(racine):
    d = avant(racine, "choix")
    for libre in (True, False):
        with service(d):
            appel("/api/login/local", {"required": not libre}, cookie=entrer())
        for voie in ("directe", "bouton", "installation"):
            with service(d, voie):
                assert local(libre, voie)["local_password"] is not libre
    print("choix fait dans la page : gardé aux mises à jour d'après", flush=True)


def libre(racine):
    # Sans mot de passe avant la mise à jour, puis mot de passe choisi depuis la page.
    for nom, reglages in (("sans-mot-de-passe", REGLAGES), ("neuve", None)):
        d = avant(racine, nom, mdp=None, reglages=reglages)
        with service(d):
            assert local(True)["setup_allowed"]
        with service(d):
            assert not local(True)["configured"]
            appel("/api/login/setup", {"password": MDP})
            local(True)
        for voie in ("directe", "bouton", "installation"):
            with service(d, voie):
                assert local(True, voie)["configured"]
    # Premier mot de passe choisi sur la machine.
    d = avant(racine, "machine", mdp=None)
    depuis_la_machine(d, "station.toml")
    with service(d):
        assert local(True)["configured"]
    print("Station libre en local : elle le reste, avec ou sans mot de passe", flush=True)


reseau()
with tempfile.TemporaryDirectory() as temp:
    for essai in (protegee, changement_de_mot_de_passe, choix_suivi, libre):
        essai(Path(temp))

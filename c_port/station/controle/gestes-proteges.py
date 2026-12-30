# SPDX-License-Identifier: AGPL-3.0-or-later
"""Accès à la page selon la provenance, et gestes qui demandent une session.

La vraie Station écoute dans un espace réseau privé (unshare -rn), sans sortie. Les adresses des
visiteurs sont fictives et ne quittent pas la machine.
"""
import base64
import http.client
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import time
from contextlib import contextmanager

programme = Path(sys.argv[1]).resolve()
prefixe = shlex.split(sys.argv[2]) if len(sys.argv) > 2 else []

STATION, PORT = "192.168.50.1", 18080
APPAREIL, ROUTEUR = "192.168.50.70", "192.168.50.65"
MACHINE = ("127.0.0.1", STATION)
AILLEURS = {"autre réseau": "10.20.30.4", "conteneur voisin": "172.17.0.70"}
MDP = "essai-local-2026"
CLE = "ed25519:" + base64.b64encode(bytes(range(32))).decode()


def reseau():
    for commande in (
            "link add lan0 type veth peer name lan1", "link set lan0 up", "link set lan1 up",
            f"addr add {STATION}/24 dev lan0",
            "link add docker0 type bridge", "link set docker0 up", "addr add 172.17.0.1/16 dev docker0",
            f"route add default via {ROUTEUR}",
            # Rien ne répond au-delà du routeur : les recherches de nom échouent tout de suite.
            "route add unreachable 0.0.0.0/1", "route add unreachable 128.0.0.0/1",
            # Adresses de visiteurs tenues par cette machine, sans être celles d'une interface.
            "route add local 192.168.50.64/26 dev lo", "route add local 172.17.0.64/26 dev lo",
            "route add local 10.20.30.0/24 dev lo"):
        subprocess.run(["ip", *commande.split()], check=True)


def appel(visiteur, route, corps=None, cookie=None, code=None, methode=None, **entetes):
    """(statut, objet JSON ou octets, cookie rendu)."""
    vers = "127.0.0.1" if visiteur == "127.0.0.1" else STATION
    h = http.client.HTTPConnection(vers, PORT, timeout=60, source_address=(visiteur, 0))
    if corps is not None:
        entetes.setdefault("Content-Type", "application/json")
        corps = corps if isinstance(corps, bytes) else json.dumps(corps).encode()
    if cookie:
        entetes["Cookie"] = cookie
    try:
        h.request(methode or ("GET" if corps is None else "POST"), route, corps, entetes)
        r = h.getresponse()
        texte = r.read()
        c = (r.getheader("Set-Cookie") or "").split(";")[0]
    finally:
        h.close()
    objet = json.loads(texte) if texte and "application/json" in (r.getheader("Content-Type") or "") else texte
    assert code is None or r.status == code, (visiteur, route, r.status, objet)
    return r.status, objet, c


@contextmanager
def service(dossier, **plus):
    vide = dossier / "materiel-simule"
    vide.mkdir(exist_ok=True)
    env = dict(PATH=os.environ["PATH"], HOME=str(dossier), STATION_LISTEN=f"0.0.0.0:{PORT}",
               STATION_BASE_DIR=str(dossier), **plus)
    for nom in ("DEV_DIR", "SYS_DIR", "SERIAL_BY_ID", "SERIAL_BY_PATH"):
        env["STATION_" + nom] = str(vide)
    for nom in ("ASAN_OPTIONS", "UBSAN_OPTIONS"):
        if nom in os.environ:
            env[nom] = os.environ[nom]
    journal = dossier / "journal"
    with journal.open("ab") as sortie:
        p = subprocess.Popen([*prefixe, programme, "-c", dossier / "station.toml"], cwd=dossier, stdout=sortie,
                             stderr=subprocess.STDOUT, env=env)
        try:
            fin = time.monotonic() + 90
            while True:
                try:
                    appel(APPAREIL, "/api/login", code=200)
                    break
                except ConnectionRefusedError:
                    assert p.poll() is None and time.monotonic() < fin, journal.read_text(errors="replace")[-3000:]
                    time.sleep(.05)
            yield p
        finally:
            if p.poll() is None:
                p.terminate()
                p.wait(timeout=60)
            assert p.returncode in (0, 76), (p.returncode, journal.read_text(errors="replace")[-3000:])


# Chaque geste protégé, avec un corps lisible : seule la session manque.
GESTES = {
    "clé des mises à jour": ("/api/settings/apply", {"change": {"op": "update_signing_key", "key": CLE}}),
    "clé, en lot": ("/api/vigie/settings/apply", {"changes": [{"op": "update_signing_key", "key": CLE}]}),
    "retour à une copie": ("/api/settings/apply", {"change": {"op": "config_restore", "name": "station.toml.avant-reglage-1"}}),
    "liaison au hub": ("/api/settings/apply", {"change": {"op": "hub_set", "pipeline": "base", "url": "https://hub.example",
                                                          "receiver_updates": True}}),
    "mises à jour par le hub": ("/api/settings/apply", {"change": {"op": "hub_station_updates", "enabled": True}}),
    "appairage": ("/api/pairing/start", {"url": "https://hub.example"}),
    "envoi d'une mise à jour": ("/api/update/upload?sha256=" + "0" * 64, b"essai"),
    "entretien": ("/api/maintenance/open", {"pipeline": "base"}),
    "réglage conseillé": ("/api/maintenance/open", {"pipeline": "base", "quick": True}),
    "page du récepteur": ("/api/receiver/webui/open", {"target": "192.0.2.1:80"}),
    "réglages sans mots de passe": ("/api/vigie/restauration/export", {"passwords": False}),
    "réglages avec mots de passe": ("/api/vigie/restauration/export", {"passwords": True}),
    "restauration": ("/api/vigie/restauration/appliquer", {"file_b64": base64.b64encode(b"{}").decode()}),
    "remise à zéro": ("/api/vigie/reset", {"confirm": True}),
}


def gestes_refuses(visiteur, dossier):
    avant = (dossier / "station.toml").read_bytes()
    for nom, (route, corps) in GESTES.items():
        _, r, _ = appel(visiteur, route, corps, code=401)
        assert r["code"] == "session_required", (nom, r)
    assert (dossier / "station.toml").read_bytes() == avant


def libre(visiteur, oui, configure):
    j = appel(visiteur, "/api/login", code=200)[1]
    assert j["local_access"] is oui and j["logged_in"] is oui and j["configured"] is configure, (visiteur, j)
    # Même un geste anodin écrit : dès qu'un mot de passe existe, il demande une session.
    appel(visiteur, "/api/vigie/demarrage/masquer", {}, code=200 if oui and not configure else 401)
    return j


def sans_mot_de_passe(dossier):
    for visiteur in (APPAREIL, ROUTEUR, *MACHINE):
        assert libre(visiteur, True, False)["setup_allowed"]
        appel(visiteur, "/api/status", code=200)
        gestes_refuses(visiteur, dossier)
    for nom, visiteur in AILLEURS.items():
        j = libre(visiteur, False, False)
        assert j["remote_blocked"] and not j["setup_allowed"], (nom, j)
        assert appel(visiteur, "/api/login/setup", {"password": MDP}, code=403)[1]["code"] == "login_setup_local_only"
        for route, corps in GESTES.values():
            assert appel(visiteur, route, corps, code=401)[1]["code"] == "login_setup_required", (nom, route)


def avec_mot_de_passe(dossier):
    cookie = appel(APPAREIL, "/api/login/setup", {"password": MDP}, code=200)[2]
    assert cookie
    # Un autre appareil de la maison peut encore regarder, sans rien changer.
    autre = "192.168.50.71"
    libre(autre, True, True)
    gestes_refuses(autre, dossier)
    for visiteur in (ROUTEUR, *MACHINE, *AILLEURS.values()):
        assert not libre(visiteur, False, True)["remote_blocked"], visiteur
        appel(visiteur, "/health")
        c = appel(visiteur, "/api/login", {"password": MDP}, code=200)[2]
        appel(visiteur, "/api/vigie/demarrage/masquer", {}, cookie=c, code=200)
    # Avec la session, les gestes sont de nouveau jugés sur leur contenu.
    assert "secrets" in appel(APPAREIL, "/api/vigie/restauration/export", {"passwords": True}, cookie=cookie, code=200)[1]
    for nom in ("envoi d'une mise à jour", "entretien", "restauration"):
        route, corps = GESTES[nom]
        s, r, _ = appel(APPAREIL, route, corps, cookie=cookie)
        assert s != 401, (nom, s, r)
    for nom in ("clé des mises à jour", "clé, en lot"):
        route, corps = GESTES[nom]
        faux = json.loads(json.dumps(corps).replace(CLE, "ed25519:abc"))
        assert appel(APPAREIL, route, faux, cookie=cookie, code=422)[1]["code"] == "settings_refused", nom
    route, corps = GESTES["clé des mises à jour"]
    appel(APPAREIL, route, corps, cookie=cookie, code=202)
    assert CLE in (dossier / "station.toml").read_text()


def entretien_ouvert(dossier):
    """Le jeton d'un entretien ouvert ne suffit pas : l'appareil qui envoie a aussi une session."""
    entree = {"kind": "tcp", "address": "127.0.0.1:9"}
    serie = {"kind": "serial", "device": "/dev/ttyUSB0", "baud": 115200}
    envois = {
        "réglage conseillé": ("/api/setup/receiver/configure", {"input": serie, "confirm": True}),
        "réglage à enregistrer": ("/api/setup/receiver/configure", {"input": serie, "confirm": True, "save_only": True}),
        "firmware": ("/api/maintenance/firmware?name=essai.bin&confirm=true", b"essai"),
        "profil": ("/api/setup/receiver/apply", {"input": entree, "model": "ublox_brut", "port": "usb", "confirm": False}),
        "profil d'avant": ("/api/setup/receiver/restore", {"input": entree, "backup": "ubx-config-avant-1.json", "confirm": False}),
    }
    cookie = appel(APPAREIL, "/api/login", {"password": MDP}, code=200)[2]
    _, r, _ = appel(APPAREIL, "/api/maintenance/open", {"pipeline": "base"}, cookie=cookie, code=200)
    ouvert = {"token": r["token"]}
    jeton = {"X-Setup-Code": r["token"]}
    for nom, (route, corps) in envois.items():
        assert appel(APPAREIL, route, corps, code=401)[1]["code"] == "session_required", nom
        s, r, _ = appel(APPAREIL, route, corps, cookie=cookie)
        assert s == 403 and r["code"] != "session_required", (nom, s, r)  # la session seule ne suffit pas non plus
        assert appel(APPAREIL, route, corps, code=401, **jeton)[1]["code"] == "session_required", nom
        s, r, _ = appel(APPAREIL, route, corps, cookie=cookie, **jeton)
        # Le récepteur de cet essai est en TCP : seul le port série demandé reste refusé.
        port_refuse = route.endswith("/configure") and s == 403 and r["code"] == "port_not_in_maintenance"
        assert s not in (401, 403) or port_refuse, (nom, s, r)
    appel(APPAREIL, "/api/maintenance/close", ouvert, cookie=cookie, code=200)
    # Le réglage conseillé de l'Accueil suit la même règle, avant la mise en pause du récepteur.
    corps = {"pipeline": "base", "quick": True}
    assert appel(APPAREIL, "/api/maintenance/open", corps, code=401)[1]["code"] == "session_required"
    assert not appel(APPAREIL, "/api/maintenance", code=200)[1]["open"]
    _, r, _ = appel(APPAREIL, "/api/maintenance/open", corps, cookie=cookie, code=200)
    appel(APPAREIL, "/api/maintenance/close", {"token": r["token"]}, cookie=cookie, code=200)


def principal():
    reseau()
    with tempfile.TemporaryDirectory() as temp:
        d = Path(temp)
        with service(d):
            sans_mot_de_passe(d)
            print("sans mot de passe : lecture et réglages courants libres,", len(GESTES), "gestes protégés", flush=True)
            avec_mot_de_passe(d)
            print("mot de passe choisi : machine, routeur et autres réseaux s'identifient", flush=True)
        with (d / "station.toml").open("a") as f:
            f.write('\n[[pipeline]]\nid = "base"\n[[pipeline.input]]\nkind = "tcp"\naddress = "127.0.0.1:9"\n')
        with service(d):
            entretien_ouvert(d)
            print("entretien ouvert : firmware et profils envoyés avec une session seulement", flush=True)
        with service(d, STATION_LOCAL_NETWORKS="10.20.30.0/24, faux, 10.0.0.0/33"):
            libre(AILLEURS["autre réseau"], True, True)
            libre(AILLEURS["conteneur voisin"], False, True)
            gestes_refuses(AILLEURS["autre réseau"], d)
        assert (d / "journal").read_text(errors="replace").count("STATION_LOCAL_NETWORKS : une valeur est ignorée") == 2
        print("réseau déclaré : traité comme le réseau local", flush=True)
        with service(d, KUBERNETES_SERVICE_HOST="192.0.2.9"):
            for visiteur in (APPAREIL, *MACHINE):
                libre(visiteur, False, True)
        print("en conteneur : personne n'est pris pour un appareil local", flush=True)


if __name__ == "__main__":
    principal()

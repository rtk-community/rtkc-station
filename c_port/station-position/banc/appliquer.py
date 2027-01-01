#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 RTK Community
"""Appliquer une position calculée, puis remettre l'ancienne : vraie Station sur 127.0.0.1, état fabriqué.

La Station « ferme » est celle qu'on publie (résultat à lire seulement) ; la Station « ouverte » est construite
avec ST_LEVE_NIVEAU=2, comme après une épreuve réussie.

Usage : python3 -I station-position/banc/appliquer.py <rtkc-station fermée> <rtkc-station ouverte>"""
import gzip
import json
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
import http.server
import urllib.error
import urllib.request

XYZ = [4231162.779, -332746.923, 4745130.681]
ANTENNE = "TRM57971.00"
echecs = []


def verifie(ok, quoi):
    if not ok:
        echecs.append(quoi)
        print(f"ÉCHEC : {quoi}", file=sys.stderr)


def port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def etat(controle="accord", verdict="ok"):
    vide = {"etat": "absent", "haut_m": None, "plat_m": None}
    mesure = {"etat": controle, "haut_m": 0.004 if controle == "accord" else 0.06, "plat_m": 0.003}
    resultat = {"antenne": ANTENNE, "galileo_non_utilise": False, "hauteur_m": 2.043, "id": "essai-1", "jour": "2026-12-20",
                "mesures_n": {}, "hours": 24.0, "products_kind": "rapid", "sigma_enu": [0.002, 0.002, 0.005], "point": "arp", "radome": "", "raisons": [] if verdict == "ok" else ["essai_un"],
                "repere": "ETRF2000 (RGF93 v2b)", "sans_antenne": 0, "verdict": verdict, "version": "essai", "epoch_year": 2026.97,
                "antenna": {"pco_neu": {"G1": [0.001, -0.002, 0.0665]}},
                "itrf2020": {"arp": [XYZ[0] - 0.5, XYZ[1], XYZ[2]], "arp_llh": [48.38, -4.49, 65.8]},
                "etrf2000": {"arp": XYZ, "arp_llh": [48.38, -4.49, 65.8]}}
    return {"applique": None, "controle": mesure, "controle_final": vide, "raison_pride": "", "raison_pride_final": "",
            "depuis_ms": 1798390800000, "essais": 0, "etape": "pret", "format": 1, "id": "essai-1", "jour": "2026-12-20",
            "options": {"arreter_apres": False, "final": False, "sortie": ""}, "pipeline": "base", "prochain_ms": None,
            "produits": {"final": None, "rapide": None}, "produits_repris": False,
            "provenance": {"autonome_ecef_m": None, "voisine": False}, "raison": "", "refus": 0, "remises": 0,
            "resultat": resultat, "resultat_final": None, "retenu_ms": None,
            "saisie": {"antenne": ANTENNE, "antenne_confirmee": False, "hauteur_m": 2.043, "radome": "", "recepteur": "",
                       "serie": ""},
            "table": None, "table_reprise": False, "vise": "rapide"}


class Hub(http.server.BaseHTTPRequestHandler):
    """Faux hub : ne répond qu'aux routes de la position ; le reste de la liaison reçoit 404."""
    recus = []

    def log_message(self, *a):
        pass

    def servir(self):
        n = int(self.headers.get("Content-Length") or 0)
        corps = self.rfile.read(n)
        r = {"/api/v1/station/position-check": (200, {"mountpoint": "ESSAI01", "reference": {"source_generation": 4}}),
             "/api/v1/station/reference-change": (200, {"applied": False}),
             "/api/v1/station/computed-position": (201, {"accepted": True, "check": "pending"})}.get(self.path, (404, {"code": "not_found"}))
        if r[0] != 404:
            Hub.recus.append((self.command, self.path, json.loads(corps) if corps else None))
        t = json.dumps(r[1]).encode()
        self.send_response(r[0])
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(t)))
        self.end_headers()
        self.wfile.write(t)

    do_GET = do_POST = servir


class Station:
    def __init__(self, prog, racine, nom, sortie_nulle=False, hauteur=2.043, avant="", hub=None, pas=None):
        self.prog, self.d = os.path.abspath(prog), os.path.join(racine, nom)
        os.makedirs(os.path.join(self.d, "position"), mode=0o700)
        self.port = port()
        nul = f'\n[[pipeline.output]]\nkind = "ntrip"\nhost = "127.0.0.1"\nport = {port()}\nmountpoint = "ESSAI"\nantenna = "null"\npassword_env = "ESSAI_MDP"\n' \
            if sortie_nulle else ""
        self.toml = os.path.join(self.d, "station.toml")
        open(self.toml, "w").write(
            f'[station]\nname = "Essai"\n\n[api]\nlisten = "127.0.0.1:{self.port}"\n\n[[pipeline]]\nid = "base"\n'
            f'[pipeline.station]\nstation_id = 7\nantenna = "{ANTENNE}     NONE"\nantenna_height_m = {hauteur}\n{avant}'
            f'[[pipeline.input]]\nkind = "tcp"\naddress = "127.0.0.1:{port()}"\n'
            f'[[pipeline.output]]\nkind = "file"\ndir = "archives"\n{nul}')
        if pas:  # enregistrement quotidien à ce pas, et aucun à 30 s
            with open(self.toml, "a") as f:
                f.write(f'\n[[pipeline.output]]\nkind = "rinex"\ndir = "rinex"\nperiod = "daily"\ninterval_s = {pas}\n')
        if hub:
            with open(os.path.join(self.d, "jeton"), "w") as f:
                f.write("st1.essai.essai\n")
            os.chmod(os.path.join(self.d, "jeton"), 0o600)
            with open(self.toml, "a") as f:
                f.write(f'\n[[hub]]\nurl = "{hub}"\ntoken_file = "jeton"\n')
        self.p = None

    def ecrire(self, e):
        with open(os.path.join(self.d, "position/etat.json"), "w") as f:
            json.dump(e, f)

    def lancer(self):
        env = dict(os.environ, STATION_OOM="continue", STATION_LOCAL_NETWORKS="127.0.0.0/8", ST_HORLOGE_ETAT="synchro",
                   ESSAI_MDP="exemple", STATION_DEV_DIR=self.d, STATION_SYS_DIR=self.d,
                   STATION_SERIAL_BY_ID=self.d + "/by-id", STATION_SERIAL_BY_PATH=self.d + "/by-path")
        self.p = subprocess.Popen([self.prog, "--config", self.toml], cwd=self.d, env=env, stdout=subprocess.DEVNULL,
                                  stderr=open(os.path.join(self.d, "journal"), "a"))
        for _ in range(300):
            try:
                self.http("GET", "/api/position/calcul")
                return
            except (urllib.error.URLError, ConnectionError):
                time.sleep(0.05)
        raise RuntimeError("la Station ne répond pas : " + open(os.path.join(self.d, "journal")).read()[-2000:])

    def http(self, methode, chemin, corps=None, entetes=None):
        q = urllib.request.Request(f"http://127.0.0.1:{self.port}{chemin}", method=methode,
                                   data=None if corps is None else json.dumps(corps).encode(),
                                   headers=dict(entetes or {}, **({"Content-Type": "application/json"} if corps is not None else {})))
        ouvreur = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        try:
            with ouvreur.open(q, timeout=10) as r:
                return r.status, json.loads(r.read())
        except urllib.error.HTTPError as e:
            t = e.read()
            return e.code, json.loads(t) if t[:1] == b"{" else {"code": t.decode()}

    def appliquer(self, **k):
        corps = {"id": "essai-1", "antenne_immobile": True, "confirm": True}
        corps.update(k)
        return self.http("POST", "/api/position/calcul/appliquer", corps)

    def relancee(self):
        try:
            code = self.p.wait(20)
        except subprocess.TimeoutExpired:
            verifie(False, "la Station n'a pas redémarré")
            return
        verifie(code == 76, f"sortie {code} au lieu de 76")
        self.lancer()

    def eteindre(self):
        if self.p and self.p.poll() is None:
            self.p.terminate()
            try:
                self.p.wait(30)
            except subprocess.TimeoutExpired:
                self.p.kill()
                verifie(False, "la Station ne s'arrête pas")

    def reglages(self):
        return open(self.toml).read()


def relecture(prog, r):
    # Deux récepteurs, le premier sans enregistrement en marche : l'écart est celui de la chaîne surveillée.
    ici = f'ecef = [{XYZ[0]}, {XYZ[1]}, {XYZ[2]}]\nframe = "ETRF2000"\n'
    s = Station(prog, r, "deux", avant=ici, pas=30.0)
    t = s.reglages()
    autre = (f'[[pipeline]]\nid = "autre"\n[pipeline.station]\nstation_id = 8\nantenna = "{ANTENNE}     NONE"\n'
             f'antenna_height_m = 2.043\necef = [{XYZ[0] + 100}, {XYZ[1]}, {XYZ[2]}]\nframe = "ETRF2000"\n'
             f'[[pipeline.input]]\nkind = "tcp"\naddress = "127.0.0.1:{port()}"\n'
             f'[[pipeline.output]]\nkind = "rinex"\ndir = "rinex-autre"\nperiod = "daily"\ninterval_s = 30.0\nenabled = false\n\n')
    open(s.toml, "w").write(t.replace("[[pipeline]]", autre + "[[pipeline]]", 1))
    d = os.path.join(s.d, "position/surveillance")
    os.makedirs(d, mode=0o700)
    with open(os.path.join(d, "suite.json"), "w") as f:
        json.dump({"format": 1, "chaine": "base", "empreinte": "x", "jours": [
            {"jour": "2026-12-20", "retenu": True, "pride": "agreed", "itrf2020": XYZ, "etrf2000": XYZ, "sigma_enu_m": None}]}, f)
    s.lancer()
    v = s.http("GET", "/api/position/calcul")[1]["surveillance"]
    verifie(v["dernier"] and v["dernier"].get("plat_m", 99) < 0.001, f"écart contre la chaîne surveillée : {v['dernier']}")
    s.eteindre()
    # Un visiteur ne reçoit ni coordonnées ni phrase qui donnerait un écart.
    s = Station(prog, r, "visiteur")
    s.ecrire(etat())
    s.lancer()
    code, j = s.http("GET", "/api/position/calcul", entetes={"X-Forwarded-For": "203.0.113.5"})  # demande relayée
    verifie(code == 200 and j["gere"] is False and j.get("jugement") is None, f"visiteur : {code} {j.get('gere')} {j.get('jugement')}")
    s.eteindre()


def a_une_seconde(prog, r):
    """Une Station qui n'enregistre qu'à 1 s n'est pas dite en attente, et sa veille est mise de côté à 30 s."""
    while time.gmtime().tm_hour == 0 and time.gmtime().tm_min < 11:  # la veille est prise dix minutes après minuit
        time.sleep(5)
    s = Station(prog, r, "seconde", pas=1.0)
    d = os.path.join(s.d, "position/surveillance")
    os.makedirs(d, mode=0o700)
    with open(os.path.join(d, "veille.json"), "w") as f:
        json.dump({"format": 1, "allumee": True, "rapide": False}, f)
    hier = time.gmtime(time.time() - 86400)
    jour = time.strftime("%Y%m%d", hier)
    source = os.path.join(s.d, "rinex", jour)
    os.makedirs(source)
    nom = f"ESSA00XXX_R_{hier.tm_year}{hier.tm_yday:03d}0000_01D"
    etiq = lambda v, e: f"{v:<60}{e}\n"
    with open(os.path.join(source, nom + "_01S_MO.rnx"), "w") as f:
        f.write(etiq(f"{3.04:9.2f}{'':11}{'OBSERVATION DATA':<20}M", "RINEX VERSION / TYPE")
                + etiq("G    1 C1C", "SYS / # / OBS TYPES") + etiq(f"{1:10.3f}", "INTERVAL") + etiq("", "END OF HEADER"))
        for t in range(120):
            f.write(time.strftime("> %Y %m %d", hier) + f" 00 {t // 60:02d}{t % 60:11.7f}  0  1\nG01{2.1e7 + t:14.3f} 7\n")
    with open(os.path.join(source, nom + "_MN.rnx"), "w") as f:
        f.write("essai\n")
    s.lancer()
    extrait = os.path.join(d, "extraits", jour, nom + "_30S_MO.rnx.gz")
    for _ in range(1800):
        if os.path.exists(extrait):
            break
        time.sleep(0.1)
    v = s.http("GET", "/api/position/calcul")[1].get("surveillance") or {}
    verifie(v.get("allumee") is True and v.get("manque") is None and v.get("extraits") == 1, f"à 1 s : {v}")
    verifie(os.path.exists(extrait) and sum(l.startswith(">") for l in gzip.open(extrait, "rt")) == 4, "journée à 1 s mise de côté à 30 s")
    s.eteindre()


def main():
    ferme, ouvert = sys.argv[1], sys.argv[2]
    with tempfile.TemporaryDirectory() as r:
        s = Station(ferme, r, "ferme")
        s.ecrire(etat())
        s.lancer()
        avant = s.reglages()
        code, j = s.appliquer()
        verifie(code == 409 and j.get("code") == "calcul_a_l_essai", f"Station publiée : {code} {j}")
        verifie(s.reglages() == avant, "Station publiée : station.toml intact")
        s.eteindre()

        for nom, e, corps, attendu in (
                ("desaccord", etat("ecart"), {}, (409, "desaccord_pride")),
                ("mobile", etat(), {"antenne_immobile": False}, (409, "antenne_immobile_requise")),
                ("autre", etat(), {"id": "essai-2"}, (404, "calcul_inconnu")),
                ("cle", etat(), {"ecef": XYZ}, (422, "corps_invalide")),
                ("confirmer", etat(), {"confirm": False}, (409, "calcul_a_confirmer")),
        ):
            s = Station(ouvert, r, nom)
            s.ecrire(e)
            s.lancer()
            avant = s.reglages()
            code, j = s.appliquer(**corps)
            verifie((code, j.get("code")) == attendu, f"{nom} : {code} {j}")
            verifie(s.reglages() == avant, f"{nom} : station.toml intact")
            s.eteindre()

        s = Station(ouvert, r, "perime", hauteur=1.5)
        s.ecrire(etat())
        s.lancer()
        code, j = s.appliquer()
        verifie(code == 409 and j.get("code") == "calcul_perime", f"hauteur changée : {code} {j}")
        s.eteindre()

        # Une sortie « null » : la position et le décalage L1 sont écrits ensemble.
        s = Station(ouvert, r, "applique", sortie_nulle=True)
        s.ecrire(etat())
        s.lancer()
        code, j = s.appliquer()
        verifie(code in (200, 202) and j.get("applied") is True, f"application : {code} {j}")
        s.relancee()
        t = s.reglages()
        verifie("ecef = [4231162.779, -332746.923, 4745130.681]" in t, "position écrite : " + t)
        verifie('frame = "ETRF2000 (RGF93 v2b)"' in t and "Station, calcul PPP du 2026-12-20, CODE provisoire" in t, "repère et origine")
        verifie("antenna_pco_l1_neu_mm = [1.0, -2.0, 66.5]" in t and f'antenna = "{ANTENNE}' in t and "station_id = 7" in t,
                "décalage L1 écrit, antenne et numéro gardés : " + t)
        code, j = s.http("GET", "/api/position/calcul")
        verifie(j.get("applique", {}) and j["applique"]["id"] == "essai-1" and j["applique"]["avant"] is None, f"noté : {j.get('applique')}")
        code, j = s.http("POST", "/api/position/calcul/remettre", {"id": "essai-1"})
        verifie(code == 409 and j.get("code") == "calcul_rien_a_remettre", f"sans position d'avant : {code} {j}")
        s.eteindre()

        ancienne = 'ecef = [4231160.0, -332740.0, 4745120.0]\nframe = "RGF93"\norigin = "rapport IGN"\n'
        s = Station(ouvert, r, "remet", avant=ancienne)
        s.ecrire(etat())
        s.lancer()
        code, j = s.appliquer()
        verifie(code in (200, 202), f"application sur une position : {code} {j}")
        s.relancee()
        verifie("4231162.779" in s.reglages() and "4231160" not in s.reglages(), "nouvelle position")
        code, j = s.http("POST", "/api/position/calcul/remettre", {"id": "essai-1"})
        verifie(code in (200, 202), f"remise : {code} {j}")
        s.relancee()
        t = s.reglages()
        verifie("ecef = [4231160.0, -332740.0, 4745120.0]" in t and 'frame = "RGF93"' in t and 'origin = "rapport IGN"' in t
                and "antenna_pco" not in t, "ancienne position remise : " + t)
        s.eteindre()

        # Le hub apprend la position appliquée, après la relance ; la Station publiée ne lui envoie rien.
        h = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Hub)
        threading.Thread(target=h.serve_forever, daemon=True).start()
        s = Station(ouvert, r, "hub", hub=f"http://127.0.0.1:{h.server_port}")
        s.ecrire(etat())
        s.lancer()
        code, j = s.appliquer()
        verifie(code in (200, 202), f"application, reliée : {code} {j}")
        s.relancee()
        for _ in range(900):
            if any(c == "/api/v1/station/computed-position" for _, c, _ in Hub.recus):
                break
            time.sleep(0.1)
        chemins = [c for _, c, _ in Hub.recus]
        verifie(chemins == ["/api/v1/station/position-check", "/api/v1/station/reference-change", "/api/v1/station/computed-position"],
                f"envoi au hub : {chemins}")
        if len(chemins) == 3:
            d = Hub.recus[2][2]
            verifie(d["kind"] == "applied" and d["mountpoint"] == "ESSAI01" and d["ecef_m"] == XYZ and d["duration_h"] == 24
                    and d["pride"]["status"] == "not_checked" and d["pride"]["reason"] == "threshold_unproven"
                    and d["ref_frame"] == "ETRF2000" and d["products"] == "rapid"
                    and d["antenna"] == {"igs_type": ANTENNE, "radome": "NONE", "arp_height_m": 2.043}, f"corps envoyé : {d}")
        code, j = s.http("GET", "/api/position/calcul")
        verifie((j.get("envoi") or {}).get("applique", {}).get("etat") == "envoye", f"état de l'envoi : {j.get('envoi')}")
        s.eteindre()
        Hub.recus = []
        s = Station(ferme, r, "ferme-hub", hub=f"http://127.0.0.1:{h.server_port}")
        s.ecrire(etat())
        s.lancer()
        code, j = s.appliquer()
        time.sleep(35)
        verifie(not Hub.recus and j.get("code") == "calcul_a_l_essai" and s.http("GET", "/api/position/calcul")[1].get("envoi") is None,
                f"Station publiée : rien n'est envoyé : {Hub.recus}")
        s.eteindre()
        h.shutdown()

        a_une_seconde(ferme, r)
        relecture(ferme, r)
    if echecs:
        sys.exit(f"appliquer : {len(echecs)} échec(s)")
    print("appliquer : 14 Stations, 0 échec")


if __name__ == "__main__":
    main()

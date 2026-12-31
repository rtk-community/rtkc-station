#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 RTK Community
"""Appliquer une position calculée, puis remettre l'ancienne : vraie Station sur 127.0.0.1, état fabriqué.

La Station « ferme » est celle qu'on publie (résultat à lire seulement) ; la Station « ouverte » est construite
avec ST_LEVE_NIVEAU=2, comme après une épreuve réussie.

Usage : python3 -I station-position/banc/appliquer.py <rtkc-station fermée> <rtkc-station ouverte>"""
import json
import os
import socket
import subprocess
import sys
import tempfile
import time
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
                "mesures_n": {}, "point": "arp", "radome": "", "raisons": [] if verdict == "ok" else ["essai_un"],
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


class Station:
    def __init__(self, prog, racine, nom, sortie_nulle=False, hauteur=2.043, avant=""):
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

    def http(self, methode, chemin, corps=None):
        q = urllib.request.Request(f"http://127.0.0.1:{self.port}{chemin}", method=methode,
                                   data=None if corps is None else json.dumps(corps).encode(),
                                   headers={"Content-Type": "application/json"} if corps is not None else {})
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
    if echecs:
        sys.exit(f"appliquer : {len(echecs)} échec(s)")
    print("appliquer : 9 Stations, 0 échec")


if __name__ == "__main__":
    main()

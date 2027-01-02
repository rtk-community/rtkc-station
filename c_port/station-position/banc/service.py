#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 RTK Community
"""Le service du calcul de position, de l'attente de la journée au contrôle par PRIDE.

Tout est fabriqué ici : journée, serveur HTTPS sur 127.0.0.1, faux calcul, faux PRIDE. La préparation des
fichiers de PRIDE est la vraie (rtkc-station --preparer-second).

Usage : python3 -I station-position/banc/service.py <service-essai> <rtkc-station>"""
import datetime
import gzip
import http.server
import json
import math
import os
import shutil
import signal
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time

JOUR = datetime.date(2026, 12, 6)
NUMERO = (JOUR - datetime.date(1970, 1, 1)).days
DOY = JOUR.timetuple().tm_yday
XYZ = [4231162.779, -332746.923, 4745130.681]
H = 2.0431
ANTENNE = "TRM57971.00"
J = 86400000
echecs = []


def verifie(ok, quoi):
    if not ok:
        echecs.append(quoi)
        print(f"ÉCHEC : {quoi}", file=sys.stderr)


ATTENTE_S = 120


def ms(jours, heures=0, minutes=0):
    return (NUMERO + jours) * J + (heures * 60 + minutes) * 60000


FAUX_CALCUL = r'''#!/usr/bin/python3 -I
import json, os, sys, time
ici = os.path.dirname(os.path.abspath(__file__))
sc = json.load(open(os.path.join(ici, "scenario.json")))
if sys.argv[1] == "--extraire-journee":  # ce que le processus d'extraction a reçu
    etat = dict(l.split(":\t", 1) for l in open("/proc/self/status").read().splitlines() if ":\t" in l)
    open(os.path.join(ici, "fils.json"), "w").write(json.dumps(
        {"oom": open("/proc/self/oom_score_adj").read().strip(), "bloques": int(etat["SigBlk"], 16)}))
if sys.argv[1] in ("--preparer-second", "--extraire-journee"):
    os.execv(sc["station"], [sc["station"]] + sys.argv[1:])
assert sys.argv[1] == "--calculer-position"
d = sys.argv[2]
q = json.load(open(os.path.join(d, "demande.json")))
open(os.path.join(ici, "demande-vue.json"), "w").write(json.dumps(q))
for n in q["fichiers"].values():
    assert os.path.isfile(os.path.join(d, n)), n
time.sleep(sc.get("dort", 0))
if q["jour"] == sc.get("echec_jour"):
    sys.exit(7)
if sc.get("sortie", 0):
    print(sc.get("ligne", "calcul_impossible : essai"), file=sys.stderr)
    sys.exit(sc["sortie"])
r = {"id": q["id"], "jour": q["jour"], "antenne": q["antenne"], "radome": q["radome"], "hauteur_m": q["hauteur_m"],
     "version": "essai", "verdict": sc.get("verdict", "ok"), "raisons": sc.get("raisons", []),
     "epoch_year": 2026.93, "hours": 24.0, "sigma_enu": [0.002, 0.002, 0.005],
     "products_kind": "final" if q["produits"] == "final" else "rapid",
     "mesures_n": {"antenne": sc["nom"]}, "sans_antenne": 0, "galileo_non_utilise": False,
     "point": "arp", "repere": "ITRF2020", "itrf2020": {"arp": sc["arp"], "arp_llh": [48.0, -4.0, 70.0]}}
open(os.path.join(d, "resultat.json"), "w").write(json.dumps(r))
'''


class Banc:
    def __init__(self, essai, station, racine):
        self.essai, self.station, self.r = essai, os.path.abspath(station), racine
        self.p = None
        self.cas = 0

    def monter(self, fichiers=True, pride=True, eprouve=False, **scenario):
        self.cas += 1
        d = self.d = os.path.join(self.r, f"cas{self.cas}")
        for n in ("rinex", "calcul", "moteur/bin", "echange", "sortie", "serveur/CODE"):
            os.makedirs(os.path.join(d, n))
        if pride:
            open(os.path.join(d, "moteur/bin/pdp3"), "w").close()
            os.chmod(os.path.join(d, "moteur/bin/pdp3"), 0o755)
        if fichiers:
            self.journee()
        nom = f"{ANTENNE:<16}NONE"
        sc = {"station": self.station, "nom": nom, "arp": [XYZ[0], XYZ[1], XYZ[2]]}
        sc.update(scenario)
        self.sc = sc
        prog = os.path.join(d, "calcul/calcul.py")
        open(prog, "w").write(FAUX_CALCUL)
        os.chmod(prog, 0o755)
        json.dump(sc, open(os.path.join(d, "calcul/scenario.json"), "w"))
        base = f"COD0OPSRAP_2026{DOY:03d}0000_01D_"
        for fin, texte in (("05M_ORB.SP3", "orbites\n"), ("01D_OSB.BIA", "biais\n"), ("30S_CLK.CLK", "horloges\n"),
                           ("01D_ERP.ERP", "rotation\n")):
            if fin != "01D_ERP.ERP" or not scenario.get("sans_rotation"):
                open(os.path.join(d, "serveur/CODE", base + fin), "w").write(texte)
        with gzip.open(os.path.join(d, "serveur/igs20.atx.gz"), "wt") as f:
            f.write("antennes\n")
        self.serveur_lancer()
        adr = f"https://127.0.0.1:{self.httpd.server_address[1]}"
        lanceur = os.environ.get("SERVICE_LANCEUR", "").split()
        self.p = subprocess.Popen(lanceur + [self.essai, f"{d}/position", f"{d}/rinex", adr + "/CODE/", adr + "/igs20.atx.gz",
                                   f"{self.r}/cert.pem", prog, f"{d}/moteur", f"{d}/echange", f"{d}/sortie"],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True,
                                  # Un signal bloqué par la Station ne doit pas le rester chez ses processus.
                                  preexec_fn=lambda: signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGUSR1}))
        self.dire(f"heure {ms(0, 12)}")
        if eprouve:
            self.dire("eprouve 1")
        self.dire("ouvrir")

    def journee(self, epoques=None):
        j = os.path.join(self.d, "rinex", JOUR.strftime("%Y%m%d"))
        os.makedirs(j, exist_ok=True)
        tete = f"{'     3.04           OBSERVATION DATA    M':<60}RINEX VERSION / TYPE\n{'':<60}END OF HEADER\n"
        corps = "".join(f"> 2026 12 06 {h:02d} 00  0.0000000  0  0\n" for h in range(24))
        corps += "> 2026 12 06 23 59 30.0000000  0  0\n"
        with gzip.open(os.path.join(j, f"BASE00XXX_R_2026{DOY:03d}0000_01D_30S_MO.rnx.gz"), "wt") as f:
            f.write(tete + corps)
        with gzip.open(os.path.join(j, f"BASE00XXX_R_2026{DOY:03d}0000_01D_MN.rnx.gz"), "wt") as f:
            f.write(f"{'     3.04           N: GNSS NAV DATA':<60}RINEX VERSION / TYPE\n{'    18':<60}LEAP SECONDS\n"
                    f"{'':<60}END OF HEADER\n")

    def serveur_lancer(self):
        dossier = os.path.join(self.d, "serveur")

        class H_(http.server.SimpleHTTPRequestHandler):
            def __init__(s, *a, **k):
                super().__init__(*a, directory=dossier, **k)

            def log_message(s, *a):
                pass

        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H_)
        c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        c.load_cert_chain(f"{self.r}/cert.pem", f"{self.r}/cle.pem")
        self.httpd.socket = c.wrap_socket(self.httpd.socket, server_side=True)
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

    def dire(self, ligne):
        self.p.stdin.write(ligne + "\n")
        self.p.stdin.flush()
        rep = []
        while True:
            l = self.p.stdout.readline()
            if not l:
                raise RuntimeError(f"le programme d'essai s'est arrêté sur « {ligne} »")
            if l == ".\n":
                return "".join(rep)
            rep.append(l)

    def etat(self):
        return json.loads(self.dire("etat"))

    def lancer(self):
        return self.dire(f"lancer {NUMERO} {ANTENNE} {H} -")

    def jusqu_a(self, etapes, n=60, pride=None, absent=False, quand=None):
        """Des tours jusqu'à l'une des étapes. Un tour n'attend que 150 ms : sous charge, un processus à part ou un
        téléchargement en demande davantage, d'où au moins `n` tours et jusqu'à ATTENTE_S. `absent` : l'étape ne doit
        pas venir, `n` tours exactement."""
        fin, i = time.monotonic() + ATTENTE_S, 0
        while True:
            self.dire("tic")
            if pride:
                pride()
            e = self.etat()
            i += 1
            if e["etape"] in etapes or (quand and quand(e)) or (i >= n and (absent or time.monotonic() >= fin)):
                return e

    def pride_repond(self, ecart=(0.0, 0.0, 0.0), code="ok"):
        dem = os.path.join(self.d, "echange/demande/demande.json")
        sortie = os.path.join(self.d, "sortie/resultat.json")
        if not os.path.exists(dem) or os.path.exists(sortie):
            return
        q = json.load(open(dem))
        for n in ("mesures.rnx", "ephemerides.rnx", "orbites.sp3", "horloges.clk", "biais.bia", "rotation.erp",
                  "antennes.atx"):
            verifie(os.path.isfile(os.path.join(self.d, "echange/demande", n)), f"fichier déposé pour PRIDE : {n}")
        verifie(open(os.path.join(self.d, "echange/demande/mesures.rnx")).read().startswith("     3.04"),
                "mesures décompressées pour PRIDE")
        r = {"version": 1, "code": code, "id": q["id"]}
        if code == "ok":
            # Le repère au sol est à la hauteur d'antenne sous le bas de l'antenne (le long de la verticale).
            # Verticale du point : latitude géodésique (WGS 84, itérée) et longitude.
            m = math
            x, y, z = XYZ
            lon, p_ = m.atan2(y, x), m.hypot(x, y)
            e2 = 6.69437999014e-3
            lat = m.atan2(z, p_ * (1 - e2))
            for _ in range(5):
                nn = 6378137.0 / m.sqrt(1 - e2 * m.sin(lat) ** 2)
                lat = m.atan2(z + e2 * nn * m.sin(lat), p_)
            haut = (m.cos(lat) * m.cos(lon), m.cos(lat) * m.sin(lon), m.sin(lat))
            ecef = [XYZ[k] - H * haut[k] + ecart[k] for k in range(3)]
            mjd = (JOUR - datetime.date(1858, 11, 17)).days
            r.update({"jour": q["jour"], "antenne": f"{ANTENNE:<16}NONE", "hauteur_m": q["hauteur_m"], "ecef_m": ecef,
                      "debut_mjd": mjd + 0.0, "fin_mjd": mjd + 86370 / 86400, "gps_seul": False, "sans_maree": True,
                      "sans_radome": False, "point": "repere_sol", "repere": "ITRF2020"})
        open(sortie, "w").write(json.dumps(r))

    def demonter(self):
        if self.p:
            self.p.stdin.close()
            try:
                self.p.wait(120)
            except subprocess.TimeoutExpired:
                self.p.kill()
                verifie(False, "le programme d'essai ne s'arrête pas")
            verifie(self.p.returncode == 0, f"cas {self.cas} : sortie {self.p.returncode}")
            self.p = None
        self.httpd.shutdown()
        self.httpd.server_close()

    def calculer(self, pride=None):
        self.lancer()
        e = self.jusqu_a(["attente_produits"], 3, absent=True)
        verifie(e["etape"] == "attente_fichier", f"avant la fin de la journée : {e['etape']}")
        self.dire(f"heure {ms(1, 0, 20)}")
        e = self.jusqu_a(["attente_produits"], 3)
        verifie(e["etape"] == "attente_produits", f"journée copiée : {e['etape']} {e['raison']}")
        self.dire(f"heure {ms(1, 18, 5)}")
        return self.jusqu_a(["pret", "refuse", "echec"], 80, pride)


def cas(b):
    # Accord : vérifiée par PRIDE.
    b.monter()
    e = b.calculer(b.pride_repond)
    verifie(e["etape"] == "pret" and e["controle"]["etat"] == "accord", f"accord : {e['etape']} {e['raison']} {e['controle']} {e['raison_pride']}")
    q = json.load(open(os.path.join(b.d, "calcul/demande-vue.json")))
    verifie(q["produits"] == "rapide" and q["voisine"] is False and q["jour"] == "2026-12-06", f"demande : {q}")
    verifie(os.listdir(os.path.join(b.d, "position/travail")) == [], "travail vidé après le contrôle")
    # Ce qui partirait au hub (contrat 24) : seuil non éprouvé, les écarts sans « d'accord ».
    c = json.loads(b.dire("envoi"))
    verifie(c and c["retained"] and c["pride"]["status"] == "not_checked" and c["pride"]["reason"] == "threshold_unproven"
            and c["pride"]["horizontal_m"] == e["controle"]["plat_m"] and c["pride"]["up_m"] == e["controle"]["haut_m"]
            and len(c["ecef_m"]) == 3
            and c["ref_frame"] == "ITRF2020" and c["observed_day"] == "2026-12-06" and 12 <= c["duration_h"] <= 24
            and c["products"] == "rapid" and c["antenna"]["radome"] == "NONE", f"envoi : {c}")
    b.demonter()

    # Désaccord de 5 cm : dit, jamais « vérifiée ».
    b.monter()
    e = b.calculer(lambda: b.pride_repond(ecart=(0.0, 0.05, 0.0)))
    c = e["controle"]
    verifie(c["etat"] == "ecart" and c["plat_m"] > 0.04, f"désaccord : {c} {e['raison_pride']}")
    v = json.loads(b.dire("envoi"))
    verifie(v and v["retained"] is False and v["ecef_m"] is None and v["sigma_enu_m"] is None and v["pride"]["status"] == "not_checked"
            and v["pride"]["reason"] == "threshold_unproven" and v["pride"]["horizontal_m"] > 0.04,
            f"désaccord : non retenu, sans coordonnées, sans verdict au hub : {v}")
    b.demonter()

    # Le jour où le seuil est éprouvé (interrupteur unique) : « agreed » et « disagreed » partent.
    for ecart, statut in (((0.0, 0.0, 0.0), "agreed"), ((0.0, 0.05, 0.0), "disagreed")):
        b.monter(eprouve=True)
        b.calculer(lambda: b.pride_repond(ecart=ecart))
        v = json.loads(b.dire("envoi"))
        verifie(v and v["pride"]["status"] == statut and v["pride"]["reason"] is None and v["pride"]["horizontal_m"] is not None,
                f"seuil éprouvé, {statut} : {v}")
        b.demonter()

    # PRIDE en échec, puis absent, puis éteint : notre calcul reste, avec la raison.
    b.monter()
    e = b.calculer(lambda: b.pride_repond(code="memoire_insuffisante"))
    verifie(e["etape"] == "pret" and e["controle"]["etat"] == "echec" and e["raison_pride"] == "memoire_insuffisante",
            f"PRIDE en échec : {e['etape']} {e['raison']} {e['controle']} {e['raison_pride']}")
    b.demonter()

    b.monter(pride=False)
    e = b.calculer()
    verifie(e["etape"] == "pret" and e["controle"]["etat"] == "absent" and e["raison_pride"] == "pride_absent",
            f"PRIDE absent : {e['etape']} {e['controle']} {e['raison_pride']}")
    b.demonter()

    b.monter()
    b.dire("pride 0")
    e = b.calculer(b.pride_repond)
    verifie(e["etape"] == "pret" and e["raison_pride"] == "pride_eteint" and not os.path.exists(os.path.join(b.d, "echange/demande")),
            f"PRIDE éteint : {e['etape']} {e['raison_pride']}")
    b.demonter()

    b.monter(sans_rotation=True)
    e = b.calculer(b.pride_repond)
    verifie(e["etape"] == "pret" and e["raison_pride"] == "produits_absents", f"sans rotation : {e['etape']} {e['raison']} prochain={e.get('prochain_ms')} {e['raison_pride']}")
    b.demonter()

    # Refus de notre règle : PRIDE n'est pas lancé.
    b.monter(verdict="refuse", raisons=["regle_d_essai_inconnue"])
    e = b.calculer(b.pride_repond)
    verifie(e["etape"] == "refuse" and not os.path.exists(os.path.join(b.d, "echange/demande")), f"refus : {e['etape']}")
    b.demonter()

    # Calcul en échec.
    b.monter(sortie=4, ligne="memoire : essai")
    e = b.calculer()
    verifie(e["etape"] == "echec" and e["raison"] == "memoire", f"mémoire : {e['etape']} {e['raison']}")
    b.demonter()

    # La diffusion passe avant : le calcul est arrêté et remis.
    b.monter(dort=30)
    b.lancer()
    b.dire(f"heure {ms(1, 0, 20)}")
    b.jusqu_a(["attente_produits"], 3)
    b.dire(f"heure {ms(1, 18, 5)}")
    e = b.jusqu_a(["calcul"], 40)
    verifie(e["etape"] == "calcul", f"calcul en marche : {e['etape']}")
    b.dire("retard 1")
    for k in range(1, 4):
        b.dire(f"heure {ms(1, 18, 5) + 11000 * k}")
        b.dire("tic")
    e = b.etat()
    verifie(e["etape"] == "attente_produits" and e["raison"] == "diffusion" and e["remises"] == 1, f"remis : {e['etape']} {e['raison']}")
    b.demonter()

    # Coupure pendant le calcul : rien ne reste, l'essai propre ne compte pas.
    b.monter(dort=30)
    b.lancer()
    b.dire(f"heure {ms(1, 0, 20)}")
    b.jusqu_a(["attente_produits"], 3)
    b.dire(f"heure {ms(1, 18, 5)}")
    b.jusqu_a(["calcul"], 40)
    b.dire("fermer")
    b.dire("ouvrir")
    e = b.etat()
    verifie(e["etape"] == "attente_produits" and e["essais"] == 0, f"reprise : {e['etape']} {e['essais']}")
    b.dire("arreter")
    verifie(b.etat()["etape"] == "inactif", "arrêter")
    b.demonter()

    # Moins de 12 h de mesures (compte gardé avec le fichier) : la journée suivante est attendue.
    b.monter()
    obs = os.path.join(b.d, "rinex", JOUR.strftime("%Y%m%d"), f"BASE00XXX_R_2026{DOY:03d}0000_01D_30S_MO.rnx.gz")
    st = os.stat(obs)
    compte = struct.pack("=6Q", 0, 1439, 2880, st.st_size, 0, 0)
    try:
        os.setxattr(obs, "user.rtkc.epochs.v1", compte)
    except OSError:
        print("attributs étendus absents : journée trop courte non essayée ici", file=sys.stderr)
    else:
        b.lancer()
        b.dire(f"heure {ms(1, 0, 20)}")
        e = b.jusqu_a(["attente_produits"], 3, quand=lambda e: e["raison"] == "journee_trop_courte")
        verifie(e["etape"] == "attente_fichier" and e["raison"] == "journee_trop_courte" and e["jour"] == "2026-12-07",
                f"moins de 12 h : {e['etape']} {e['raison']} {e['jour']}")
    b.demonter()

    # Aucune journée : échec deux jours après, pas d'attente sans fin.
    b.monter(fichiers=False)
    b.lancer()
    b.dire(f"heure {ms(3, 1)}")
    e = b.jusqu_a(["echec"], 3)
    verifie(e["etape"] == "echec" and e["raison"] == "journee_absente", f"sans journée : {e['etape']} {e['raison']}")
    b.demonter()


def surveillance(b, gardes, pleine=False):
    """`gardes` : jours d'enregistrements gardés par la purge de la Station."""
    extrait = lambda: os.path.join(b.d, "position-veille/extraits", JOUR.strftime("%Y%m%d"))

    def vue():
        return json.loads(b.dire("veille_etat"))

    def definitives():
        d = os.path.join(b.d, "serveur/CODE/2026")
        os.makedirs(d, exist_ok=True)
        for fin in ("05M_ORB.SP3", "01D_OSB.BIA", "30S_CLK.CLK", "01D_ERP.ERP"):
            with gzip.open(os.path.join(d, f"COD0OPSFIN_2026{DOY:03d}0000_01D_{fin}.gz"), "wt") as f:
                f.write("definitif\n")

    # Version non éprouvée : éteinte d'origine, rien n'est mis de côté.
    b.monter()
    anciens = []
    if pleine:  # suite au plus : la référence du mouvement (14 premières journées retenues) doit rester
        d = os.path.join(b.d, "position-veille")
        os.makedirs(d, mode=0o700)
        anciens = [str(datetime.date(2026, 1, 1) + datetime.timedelta(k)) for k in range(120)]
        with open(os.path.join(d, "suite.json"), "w") as f:
            json.dump({"format": 1, "chaine": "base", "empreinte": "TRM57971.00||2.0431|essai",
                       "jours": [{"jour": j, "retenu": k != 2, "pride": "agreed", "itrf2020": None, "etrf2000": None,
                                  "sigma_enu_m": None} for k, j in enumerate(anciens)]}, f)
    b.dire("veille_ouvrir")
    b.dire(f"heure {ms(1, 0, 20)}")
    b.dire("veille_tic")
    e = vue()
    verifie(e["allumee"] is False and e["rapide"] is False and e["extraits"] == 0 and not os.path.exists(extrait()),
            f"éteinte d'origine : {e}")
    # Allumée : la veille est mise de côté, et la purge des enregistrements ne l'emporte pas (7 jours ou 1 jour
    # gardés, le calcul n'a lieu que deux semaines plus tard).
    b.dire("veille_regler 1 definitives")
    b.dire("veille_tic")
    for _ in range(20):
        b.dire("veille_tic")
        if os.path.isdir(extrait()) and sorted(n[-6:] for n in os.listdir(extrait())) == ["rnx.gz", "rnx.gz"]:
            break
    fils = json.load(open(os.path.join(b.d, "calcul/fils.json")))
    verifie(fils == {"oom": "1000", "bloques": 0}, f"processus d'extraction : tué avant la diffusion, aucun signal bloqué : {fils}")
    obs = [n for n in os.listdir(extrait()) if "_30S_MO" in n]
    verifie(len(obs) == 1 and os.stat(os.path.join(extrait(), obs[0])).st_nlink == 1, f"extrait à 30 s, à part : {os.listdir(extrait())}")
    definitives()
    b.dire(f"heure {ms(8)}")
    b.dire("veille_tic")
    e = vue()
    verifie(e["extraits"] == 1 and len(e["jours"]) == len(anciens), f"trop tôt pour les définitives : {e['extraits']}")
    # La vraie purge des enregistrements, comme la Station la fait, emporte la journée d'origine.
    origine = os.path.join(b.d, "rinex", JOUR.strftime("%Y%m%d"))
    b.dire(f"heure {ms(gardes + 2, 1)}")
    b.dire(f"purge {gardes}")
    verifie(not os.path.exists(origine) and os.path.isdir(extrait()), f"purge à {gardes} jour(s) : l'extrait reste")
    b.dire(f"heure {ms(14, 1)}")
    for _ in range(120):
        b.dire("veille_tic")
        b.pride_repond()
        e = vue()
        if len(e["jours"]) and e["jours"][-1]["jour"] == "2026-12-06" and not e["extraits"]:
            break
    j = e["jours"]
    if pleine:
        # 14 retenues : les 15 premières dates moins la journée écartée ; la plus ancienne ensuite sort.
        garde = [x["jour"] for x in j[:15]]
        verifie(len(j) == 120 and garde == anciens[:15] and j[15]["jour"] == anciens[16], f"référence gardée : {len(j)} {garde}")
        j = j[-1:]
    verifie(len(j) == 1 and j[0]["jour"] == "2026-12-06" and j[0]["retenu"] and j[0]["pride"] == "agreed" and len(j[0]["itrf2020"]) == 3,
            f"journée notée : {e}")
    verifie(not os.path.exists(extrait()), "extrait effacé après le calcul")
    c = json.loads(b.dire("veille_envoi"))
    verifie(c and c["retained"] and c["products"] == "final" and c["observed_day"] == "2026-12-06" and c["pride"]["status"] == "not_checked"
            and c["pride"]["reason"] == "threshold_unproven" and c["pride"]["horizontal_m"] is not None,
            f"journée signalée : {c}")
    vu = json.load(open(os.path.join(b.d, "calcul/demande-vue.json")))
    verifie(vu["produits"] == "final", f"données définitives : {vu['produits']}")
    # Autre antenne : la suite repart de zéro.
    b.dire("antenne LEIAR25.R4")
    b.dire("veille_tic")
    verifie(vue()["jours"] == [], "antenne changée : suite vidée")
    b.demonter()


def bloquee(b):
    """Une journée qui échoue à chaque fois ne retient pas les suivantes ; un dossier resté à moitié part."""
    veille_ = datetime.timedelta(1)
    avant = (JOUR - veille_).strftime("%Y-%m-%d")
    b.monter(echec_jour=avant)
    d = os.path.join(b.d, "position-veille")
    extraits = os.path.join(d, "extraits")
    for jour, doy in ((JOUR - veille_, DOY - 1), (JOUR, DOY)):
        x = os.path.join(extraits, jour.strftime("%Y%m%d"))
        os.makedirs(x, mode=0o700)
        for fin in ("30S_MO", "MN"):
            shutil.copy(os.path.join(b.d, "rinex", JOUR.strftime("%Y%m%d"), f"BASE00XXX_R_2026{DOY:03d}0000_01D_{fin}.rnx.gz"),
                        os.path.join(x, f"BASE00XXX_R_2026{doy:03d}0000_01D_{fin}.rnx.gz"))
    coupe = os.path.join(extraits, "20261201")  # Station tuée pendant l'extraction : les éphémérides seules
    os.makedirs(coupe)
    open(os.path.join(coupe, "BASE00XXX_R_20263350000_01D_MN.rnx.gz"), "w").close()
    open(os.path.join(coupe, "BASE00XXX_R_20263350000_01D_30S_MO.rnx.gz.tmp"), "w").close()
    serveur = os.path.join(b.d, "serveur/CODE/2026")
    os.makedirs(serveur, exist_ok=True)
    for doy in (DOY - 1, DOY):
        for fin in ("05M_ORB.SP3", "01D_OSB.BIA", "30S_CLK.CLK", "01D_ERP.ERP"):
            with gzip.open(os.path.join(serveur, f"COD0OPSFIN_2026{doy:03d}0000_01D_{fin}.gz"), "wt") as f:
                f.write("definitif\n")
    shutil.rmtree(os.path.join(b.d, "rinex"))
    b.dire("veille_ouvrir")
    verifie(not os.path.exists(coupe), "dossier sans observations retiré au démarrage")
    b.dire("veille_regler 1 definitives")
    jours, compte = [], None
    for k in range(48):
        b.dire(f"heure {ms(14, 1) + k * 7 * 3600000}")
        for _ in range(12):
            b.dire("veille_tic")
            b.pride_repond()
        jours = json.loads(b.dire("veille_etat"))["jours"]
        if os.path.exists(os.path.join(d, "suite.json")):
            compte = json.load(open(os.path.join(d, "suite.json"))).get("echec") or compte
        if len(jours) == 2:
            break
    verifie([(j["jour"], j["retenu"]) for j in jours] == [(avant, False), (JOUR.strftime("%Y-%m-%d"), True)],
            f"après trois échecs, la journée suivante : {[(j['jour'], j['retenu']) for j in jours]}")
    verifie(compte == {"jour": avant, "n": 3}, f"échecs comptés sur la carte : {compte}")
    b.demonter()


def mouvement(b):
    """La suite jugée par la règle du protocole, avec des seuils d'essai."""
    for nom, saut, attendu in (("immobile", 0.0, "stable"), ("saut", 0.05, "moved_suspected"), ("court", None, "not_enough")):
        b.monter()
        d = os.path.join(b.d, "position-veille")
        os.makedirs(d, mode=0o700)
        jours = []
        for k in range(16 if saut is None else 20):
            x = [4201000.0 + (saut if saut and k >= 17 else 0.0), 189000.0, 4780000.0]
            jours.append({"jour": str(datetime.date(2026, 1, 1) + datetime.timedelta(k)), "retenu": True, "pride": "agreed",
                          "itrf2020": x, "etrf2000": x, "sigma_enu_m": None})
        with open(os.path.join(d, "suite.json"), "w") as f:
            json.dump({"format": 1, "chaine": "base", "empreinte": "x", "jours": jours}, f)
        b.dire("veille_ouvrir")
        etat = json.loads(b.dire("veille_etat"))["etat"]
        verifie(etat == attendu, f"mouvement {nom} : {etat}")
        b.demonter()


def avis(b):
    """Allumée toute seule (mise à jour) : un avis, une fois ; « Compris » survit à la relance."""
    b.monter()
    d = os.path.join(b.d, "position-veille")
    os.makedirs(d, mode=0o700)
    with open(os.path.join(d, "veille.json"), "w") as f:
        json.dump({"format": 1, "allumee": True, "rapide": False}, f)
    b.dire("veille_ouvrir")
    b.dire(f"heure {ms(1, 0, 20)}")
    b.dire("veille_tic")
    verifie(json.loads(b.dire("veille_etat"))["avis"] is True, "avis à montrer")
    b.dire("veille_lu")
    verifie(json.loads(b.dire("veille_etat"))["avis"] is False, "avis lu")
    b.dire("veille_ouvrir")
    b.dire("veille_tic")
    verifie(json.loads(b.dire("veille_etat"))["avis"] is False, "lu, même après la relance")
    b.demonter()


def main():
    essai, station = sys.argv[1], sys.argv[2]
    with tempfile.TemporaryDirectory() as r:
        subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes",
                        "-days", "2", "-subj", "/CN=essai", "-addext", "subjectAltName=IP:127.0.0.1",
                        "-addext", "basicConstraints=critical,CA:FALSE",
                        "-keyout", f"{r}/cle.pem", "-out", f"{r}/cert.pem"], check=True, capture_output=True)
        b = Banc(essai, station, r)
        cas(b)
        surveillance(b, 7)
        surveillance(b, 1)
        surveillance(b, 7, pleine=True)
        avis(b)
        mouvement(b)
        bloquee(b)
    if echecs:
        sys.exit(f"service du calcul : {len(echecs)} échec(s)")
    print(f"service du calcul : {b.cas} cas, 0 échec")


if __name__ == "__main__":
    main()

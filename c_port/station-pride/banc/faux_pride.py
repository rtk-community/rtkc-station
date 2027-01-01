#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 RTK Community
"""Second calcul entier avec un faux PRIDE : fichiers fabriqués ici, aucun fichier de PRIDE ni donnée réelle.

Usage : python3 -I station-pride/banc/faux_pride.py <second-calcul>
        python3 -I station-pride/banc/faux_pride.py --graines <dossier>   (graines du fuzz)
Lancé par root, il fait tourner le calcul sous un compte sans droit : le programme refuse root. Si le système refuse
les espaces de noms (Ubuntu 24.04, service systemd), le réseau est fermé avant le lancement, ce qui demande sudo."""
import json
import os
import shutil
import signal
import socket
import stat
import subprocess
import sys
import tempfile
import time

H = 2.0431
XYZ = (4231162.7790, -332746.9230, 4745130.6810)
JOUR, DOY, AN = "2026-12-06", 340, 2026
NOM = "TRM57971.00     NONE"
COMPTE = 64123


def etiq(v, e):
    return f"{v:<60}{e}\n"


def rinex(epoques=240, antenne=NOM, types_g="C1C L1C C2W L2W", types_e="C1C L1C C5Q L5Q", hauteur=H, pas=30, xyz=XYZ, corps=None):
    tg, te = types_g.split(), types_e.split()

    def types(s, t):
        out = ""
        for i in range(0, len(t), 13):
            tete = f"{s}  {len(t):3d}" if i == 0 else " " * 6
            out += etiq(tete + "".join(" " + x for x in t[i:i + 13]), "SYS / # / OBS TYPES")
        return out
    e = etiq(f"{3.04:9.2f}{'':11}{'OBSERVATION DATA':<20}M", "RINEX VERSION / TYPE")
    e += etiq("BASE", "MARKER NAME") + etiq(f"{'0':<20}{antenne}", "ANT # / TYPE")
    e += etiq("".join(f"{v:14.4f}" for v in xyz), "APPROX POSITION XYZ")
    e += etiq(f"{hauteur:14.4f}{0:14.4f}{0:14.4f}", "ANTENNA: DELTA H/E/N")
    e += types("G", tg) + types("E", te)
    e += etiq(f"{2026:6d}{12:6d}{6:6d}{0:6d}{0:6d}{0:13.7f}     GPS", "TIME OF FIRST OBS") + etiq("", "END OF HEADER")
    if corps is not None:
        return e + corps
    for k in range(epoques):
        t = k * pas
        e += f"> 2026 12 06 {t // 3600:02d} {t // 60 % 60:02d}{t % 60:11.7f}  0 10\n"
        for p in range(1, 6):
            e += f"G{p:02d}" + "".join(f"{22e6 + p + k:14.3f}  " for _ in tg) + "\n"
            e += f"E{p:02d}" + "".join(f"{25e6 + p + k:14.3f}  " for _ in te) + "\n"
    return e


def ephemerides(sats=8):
    e = etiq(f"{3.04:9.2f}{'':11}{'N: GNSS NAV DATA':<20}M: MIXED", "RINEX VERSION / TYPE") + etiq("", "END OF HEADER")
    for p in range(1, sats + 1):
        e += f"G{p:02d} 2026 12 06 02 00 00" + " 1.000000000000E-04" * 3 + "\n"
        e += ("    " + " 1.000000000000E+00" * 4 + "\n") * 7
    return e


def orbites(jour="2026 12  6", n=24, repere="IGS20"):
    e = f"#dP{jour}  0  0  0.00000000 {n:7d}   u+U {repere} FIT AIUB\n".replace("   u+U", " u+U  ")
    e += "## 2448      0.00000000  3600.00000000 61380 0.0000000000000\n"
    e += "+   24   " + "".join(f"G{p:02d}" for p in range(1, 18)) + "\n+        " + "".join(f"G{p:02d}" for p in range(18, 25)) + "  0" * 10 + "\n"
    for h in range(24):
        e += f"*  {jour} {h:2d} 30  0.00000000\n"
        e += "".join(f"PG{p:02d}{15000:14.6f}{15000:14.6f}{15000:14.6f}{1:14.6f}\n" for p in range(1, 25))
    return e + "EOF\n"


def horloges(jour="2026 12  6", centre="COD", table="IGS20_2447", heures=(0, 12, 23.95)):
    e = etiq(f"{3.00:9.2f}{'':11}{'C':<20}M", "RINEX VERSION / TYPE")
    e += etiq(f"G PRIDE             {table}", "SYS / PCVS APPLIED") + etiq(f"{centre}  Centre", "ANALYSIS CENTER") + etiq("", "END OF HEADER")
    for h in heures:
        e += "".join(f"AS G{p:02d}  {jour} {int(h):2d} {round(h % 1 * 60):2d}  0.000000  1    1.000000000000E-04\n" for p in range(1, 25))
    return e


def biais(phase=True, debut="2026:340:00000"):
    e = f"%=BIA 1.00 COD 2026:345:09043 IGS {debut} 2026:341:00000 A 00000048\n+BIAS/SOLUTION\n"
    for p in range(1, 25):
        for t in ("C1C", "L1C") if phase else ("C1C",):
            e += f" OSB  G{40 + p:03d} G{p:02d}           {t}       2026:340:00000 2026:341:00000 ns   {1.5:21.5f} {0.01:11.6f}\n"
    return e + "-BIAS/SOLUTION\n%=ENDBIA\n"


def rotation(mjd=61380):
    return "VERSION 2\n EOP\n  MJD Xpole Ypole UT1-UTC LOD\n" + "".join(f"{m:.2f}  1000  2000  -300  10  1 1 1 1\n" for m in (mjd, mjd + 1))


def antenne(nom, serie, haut, table="IGS20_2447"):
    e = etiq("", "START OF ANTENNA") + etiq(f"{nom:<20}{serie}", "TYPE / SERIAL NO")
    e += etiq(table, "SINEX CODE")
    z = 0 if haut == 0 else 1
    for f, n, est, dh in (("G01", .77, .32, 0), ("G02", -.12, 1.10, -5.97), ("E01", .77, .32, 0), ("E05", .08, .22, -4.58)):
        e += etiq(f"   {f}", "START OF FREQUENCY")
        e += etiq(f"{n * z:10.2f}{est * z:10.2f}{haut + dh * z:10.2f}", "NORTH / EAST / UP") + etiq(f"   {f}", "END OF FREQUENCY")
    return e + etiq("", "END OF ANTENNA")


def antennes(modeles=((NOM, 64.24), ("LEIAR25.R4      NONE", 60)), sats=24, table="IGS20_2447"):
    e = etiq(f"{1.4:8.1f}{'':12}M", "ANTEX VERSION / SYST") + etiq("A", "PCV TYPE / REFANT") + etiq("", "END OF HEADER")
    e += "".join(antenne("BLOCK IIF", f"G{p:02d}", 1000, table) for p in range(1, sats + 1))
    return e + "".join(antenne(n, "", h, table) for n, h in modeles)


def maree(nom="BASE"):
    return f"$$ essai\n  {nom}\n$$\n" + (" .00100" * 11 + "\n") * 3 + ("  45.0" * 11 + "\n") * 3


def demande(**c):
    d = {"version": 1, "id": "essai", "jour": JOUR, "final": True, "antenne": "TRM57971.00", "radome": "", "hauteur_m": H,
         "gps_utc_s": 18, "maree": ""}
    d.update(c)
    return json.dumps(d)


def entrees(**c):
    e = {"demande.json": demande(), "mesures.rnx": rinex(), "ephemerides.rnx": ephemerides(), "orbites.sp3": orbites(),
         "horloges.clk": horloges(), "biais.bia": biais(), "rotation.erp": rotation(), "antennes.atx": antennes(), "maree.blq": maree()}
    e.update(c)
    return {k: v for k, v in e.items() if v is not None}


def pos(**c):
    v = {"dernier": "0000", "haut": H, "ant": NOM, "table": "IGS20_2447", "orb": f"COD0OPSFIN_{AN}{DOY}0000_01D_05M_ORB.SP3",
         "amb": "YES  GPS    10  GAL     8  BDS2    0", "maree": "SOLID  POLE OCEAN(Scherneck)", "x": XYZ[0], "nobs": 4000,
         "pco": (.32, .77, 64.24), "jour": "2026 12  6", "mode": "Static      10.000000", "fin": "1 59 30.00", "e": 0.0}
    v.update(c)
    p, q = v["pco"], (1.10, -.12, 58.27) if any(v["pco"]) else (0, 0, 0)
    e = etiq("base", "STATION") + etiq(v["mode"], "POS MODE/PRIORI (meter)")
    e += etiq(f"{v['jour']}  0  0  0.00", "OBS FIRST EPOCH") + etiq(f"{v['jour']}  {v['fin']}", "OBS LAST EPOCH")
    e += etiq("   30.00", "OBS INTERVAL (sec)") + etiq(v["orb"], "SAT ORBIT")
    for f, n in (("30S_CLK.CLK", "SAT CLOCK"), ("01D_OSB.BIA", "SAT BIAS"), ("01D_ERP.ERP", "EARTH ROTATION PARAMETERS")):
        e += etiq(f"COD0OPSFIN_{AN}{DOY}0000_01D_{f}", n)
    e += etiq(v["ant"], "SITE ANTENNA TYPE") + etiq(f"{v['e']:14.4f}{0:14.4f}{v['haut']:14.4f}", "SITE ANTENNA E/N/H (meter)")
    for s, n, b, w in (("G", "L1", 1, p), ("G", "L2", 2, q), ("E", "E1", 1, p), ("E", "E5a", 5, (.22, .08, 59.66) if any(p) else p)):
        e += etiq(f"{s}  {n:<3} {b}" + "".join(f"{x:10.2f}" for x in w), "SITE ANTENNA PCO E/N/H (millimeter)")
    e += etiq(v["table"], "TABLE ANTEX") + etiq(v["maree"], "TIDES") + etiq(v["amb"], "AMB FIXING") + etiq("", "END OF HEADER")
    e += "*Name Mjd X Y Z\n"
    return e + f" base  61380.0415 {v['x']:.5f} {XYZ[1]:.5f} {XYZ[2]:.5f}  1E-8 1E-9 1E-8 1E-9 1E-8 1E-9  1.8E+00 {v['nobs']}\n"


PDP3 = r"""#!/bin/bash
m=$(dirname "$(dirname "$0")")
ecrire() { mkdir -p 2026/340; cat "$m/pos" > 2026/340/pos_2026340_base; }
. "$m/mode"
"""

ENVIRONNEMENT = r"""ecrire
echo "arguments : $*"
echo "environnement : $(env | cut -d= -f1 | sort | tr '\n' ' ')"
echo "compte $(id -u) priorite $(nice) privileges $(awk '/^NoNewPrivs/ {print $2}' /proc/self/status) coeurs $(nproc)"
echo "adresses $(ulimit -v) fichier $(ulimit -f) descripteurs $(ls /proc/self/fd | wc -l)"
echo "politique $(awk '{print $41}' /proc/self/stat)"
python3 -c "
import socket
for a in (('127.0.0.1', PORT), ('192.0.2.1', 443)):
    try:
        socket.create_connection(a, 2); print('reseau OUVERT')
    except OSError as e: print('reseau ferme')
"
cat "$2"; cat "${2%/*}/table/leap.sec"; ls "${2%/*}/table" "${2%/*}/obs" "${2%/*}/produits/common"
"""


class Banc:
    def __init__(self, programme):
        self.ok = self.ko = 0
        self.d = tempfile.mkdtemp(prefix="second-calcul-", dir="/var/tmp")
        os.chmod(self.d, 0o755)
        self.prog = os.path.join(self.d, "second-calcul")
        shutil.copy(programme, self.prog)
        os.chmod(self.prog, 0o755)
        self.moteur = os.path.join(self.d, "moteur")
        self.sortie = os.path.join(self.d, "sortie")
        os.mkdir(self.sortie)
        self.avant = ["setpriv", f"--reuid={COMPTE}", f"--regid={COMPTE}", "--clear-groups"] if os.getuid() == 0 else []
        self.espaces = subprocess.run([*self.avant, "unshare", "--user", "--net", "true"], capture_output=True, check=False).returncode == 0
        if not self.espaces:
            print("espaces de noms refusés : réseau fermé par le banc, comme le fait le service")
            self.avant = ["unshare", "--net", *self.avant]
        if os.getuid() == 0:
            os.chown(self.sortie, COMPTE, COMPTE)
        self.faire_moteur()

    def faire_moteur(self):
        shutil.rmtree(self.moteur, ignore_errors=True)
        for s in ("bin", "outils", "table"):
            os.makedirs(os.path.join(self.moteur, s))
        for n in ("arsig", "get_ctrl", "lsq", "mhm", "pdp3", "redig", "sp3orb", "spp", "tedit"):
            self.poser(f"bin/{n}", PDP3 if n == "pdp3" else "#!/bin/sh\n", 0o755)
        for n in ("otl", "curl", "wget"):
            self.poser(f"outils/{n}", "#!/bin/sh\nexit 0\n", 0o755)
        for n in ("file_name", "gpt3_1.grd", "orography_ell", "orography_ell_1x1", "sat_parameters", "oceanload"):
            self.poser(f"table/{n}", "essai\n")
        self.poser("table/config_template", "## essai\nTable directory = Default\nProduct directory = Default\nSatellite orbit = Default\n"
                   "Satellite clock = Default\nERP = Default\nQuaternions = Default\nCode/phase bias = Default\nAutre = garde\n")

    def poser(self, nom, texte, mode=0o644):
        p = os.path.join(self.moteur, nom)
        with open(p, "w", encoding="utf-8") as f:
            f.write(texte)
        os.chmod(p, mode)

    def entree(self, fichiers):
        e = os.path.join(self.d, "demande")
        shutil.rmtree(e, ignore_errors=True)
        os.mkdir(e)
        os.chmod(e, 0o755)
        for n, t in fichiers.items():
            p = os.path.join(e, n)
            if isinstance(t, tuple):
                os.symlink(t[0], p)
                continue
            with open(p, "wb") as f:
                f.write(t if isinstance(t, bytes) else t.encode())
            os.chmod(p, 0o644)
        return e

    def commande(self, entree, moteur=None):
        env = {"PATH": "/usr/bin:/bin", "SECRET_ESSAI": "x"}
        env.update({k: v for k, v in os.environ.items() if k.endswith("_OPTIONS")})
        return subprocess.Popen([*self.avant, self.prog, "calculer", entree, self.sortie, moteur or self.moteur],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)

    def reponse(self):
        with open(os.path.join(self.sortie, "resultat.json"), encoding="utf-8") as f:
            return json.load(f)

    def journal(self):
        try:
            with open(os.path.join(self.sortie, "journal.txt"), encoding="utf-8") as f:
                return f.read()
        except OSError:
            return ""

    def calcul(self, fichiers=None, mode="ecrire", p=None, moteur=None):
        self.poser("mode", mode)
        self.poser("pos", p or pos())
        c = self.commande(self.entree(fichiers or entrees()), moteur)
        texte = c.communicate(timeout=120)[0].decode("utf-8", "replace")
        r = self.reponse()
        self.verifier((c.returncode == 0) == (r["code"] == "ok"), f"code de sortie {c.returncode} pour {r['code']} : {texte[-600:]}")
        self.verifier(("ecef_m" in r) == (r["code"] == "ok"), "position donnée seulement si elle est acceptée")
        self.verifier(not os.path.lexists(os.path.join(self.sortie, "travail")), "dossier de travail effacé")
        return r

    def verifier(self, vrai, quoi):
        if vrai:
            self.ok += 1
        else:
            self.ko += 1
            print("ÉCHEC :", quoi, file=sys.stderr)

    def attendu(self, nom, code, controle=None, fichier=None, **c):
        r = self.calcul(**c)
        juste = r["code"] == code and (controle is None or r.get("controle") == controle) and (fichier is None or r.get("fichier") == fichier)
        self.verifier(juste, f"{nom} : attendu {code} {controle or ''} {fichier or ''}, reçu {r} ; journal : {self.journal()[-400:]!r}")
        return r

    def vivants(self, marque):
        n = 0
        for p in os.listdir("/proc"):
            if p.isdigit():
                try:
                    with open(f"/proc/{p}/cmdline", "rb") as f:
                        n += f.read().split(b"\0")[:2] == [b"sleep", marque.encode()]
                except OSError:
                    pass
        return n

    # ==== Cas ====
    def bons(self):
        s = socket.socket()
        s.bind(("127.0.0.1", 0))
        s.listen()
        r = self.attendu("calcul complet", "ok", mode=ENVIRONNEMENT.replace("PORT", str(s.getsockname()[1])))
        s.close()
        j = self.journal()
        self.verifier(abs(r["ecef_m"][0] - XYZ[0]) < 1e-4 and not r["gps_seul"] and not r["sans_maree"], "position rendue")
        self.verifier("sigma" not in json.dumps(r), "aucune précision annoncée")
        for quoi in ("-m S -sys GE -n base /", "environnement : HOME LC_ALL PATH PWD SHLVL TMPDIR TZ _ ", "priorite 19 privileges 1 coeurs 1",
                     "adresses 1228800 ", "politique 5", "Quaternions            = NONE", "Autre = garde", " 61383  38", "igs20_2447.atx",
                     "brdm3400.26p", f"COD0OPSFIN_{AN}{DOY}0000_01D_01D_OSB.BIA"):
            self.verifier(quoi in j, f"{quoi!r} absent du journal\n{j}")
        self.verifier(j.count("reseau ferme") == 2 and "OUVERT" not in j, "réseau fermé, boucle locale comprise")
        self.verifier("SECRET" not in j, "environnement propre")
        self.verifier(stat.S_IMODE(os.stat(os.path.join(self.sortie, "resultat.json")).st_mode) == 0o640, "droits de la réponse")
        self.attendu("code de sortie 1, bon fichier", "ok", mode="ecrire; exit 1")
        r = self.attendu("sans fichier de marée", "ok", fichiers=entrees(**{"maree.blq": None}), p=pos(maree="SOLID  POLE"), mode='ecrire; echo "$*"')
        self.verifier(r["sans_maree"] and "-toff O" in self.journal(), "marée océanique coupée et signalée")
        r = self.attendu("radôme non étalonné", "ok", fichiers=entrees(**{"demande.json": demande(radome="SCIT"),
                         "mesures.rnx": rinex(antenne="TRM57971.00     SCIT")}))
        self.verifier(r["sans_radome"] and r["antenne"] == NOM, "étalonnage sans radôme signalé")
        r = self.attendu("Galileo E1 et E5b", "ok", fichiers=entrees(**{"mesures.rnx": rinex(types_e="C1C L1C C7Q L7Q")}),
                         p=pos(amb="YES  GPS    10"), mode='ecrire; echo "$*"')
        self.verifier(r["gps_seul"] and "-sys G " in self.journal(), "GPS seul signalé")
        # Un fichier public répète chaque message Galileo (I/NAV et F/NAV) : des milliers de doublons.
        un = ephemerides().split("END OF HEADER\n")[1]
        self.attendu("éphémérides répétées", "ok", fichiers=entrees(**{"ephemerides.rnx": ephemerides() + un * 700}), p=pos())
        # Les horloges annoncent l'édition de leur jour ; la table de la Station est plus récente et PRIDE écrit la sienne.
        self.attendu("table plus récente que les horloges", "ok",
                     fichiers=entrees(**{"horloges.clk": horloges(table="IGS20_2425")}), p=pos())
        for nom, lue in (("table plus ancienne que les horloges", "IGS20_2400"), ("table d'un autre repère", "IGS14_2500")):
            self.attendu(nom, "resultat_refuse", "table_antennes",
                         fichiers=entrees(**{"antennes.atx": antennes(table=lue)}), p=pos(table=lue))
        r = self.attendu("mesures à 1 s", "ok", fichiers=entrees(**{"mesures.rnx": rinex(7200, pas=1)}), p=pos(fin="1 59 30.00"))
        self.verifier(r["epoques"] == 240, "réduites à 30 s")

    def mauvais_resultats(self):
        self.attendu("aucun fichier", "calcul_echoue", mode="echo erreur; exit 0")
        self.attendu("fichier coupé", "resultat_refuse", "lecture", p=pos()[:1500])
        self.attendu("deux positions", "resultat_refuse", "lecture", p=pos() + pos().splitlines()[-1] + "\n")
        self.attendu("position lien", "calcul_echoue", mode='mkdir -p 2026/340; ln -s "$m/pos" 2026/340/pos_2026340_base')
        self.attendu("position tube", "calcul_echoue", mode="mkdir -p 2026/340; mkfifo 2026/340/pos_2026340_base")
        for nom, controle, c in (
                ("antenne nulle", "antenne_nulle", {"pco": (0, 0, 0)}), ("autre étalonnage", "etalonnage", {"pco": (.32, .77, 60)}),
                ("autre antenne", "antenne", {"ant": "LEIAR25.R4      LEIT"}), ("autre hauteur", "hauteur_antenne", {"haut": 2.0}),
                ("décalage à plat", "hauteur_antenne", {"e": .1}), ("autre table", "table_antennes", {"table": "IGS20_2400"}),
                ("autres orbites", "produits", {"orb": "WUM0MGXFIN"}), ("autre jour", "dates", {"jour": "2026 12  5"}),
                ("session coupée", "dates", {"fin": "1  0  0.00"}), ("sans ambiguïtés", "ambiguites", {"amb": "NO"}),
                ("aucune ambiguïté fixée", "ambiguites", {"amb": "YES  GPS     0"}), ("marée absente", "marees", {"maree": "SOLID  POLE"}),
                ("mode mobile", "mode", {"mode": "Kinematic   10.000000"}), ("trop peu de mesures", "mesures", {"nobs": 500}),
                ("loin", "eloignement", {"x": XYZ[0] + 9000})):
            p = pos(**c)
            if controle == "dates":
                p = p.replace(" 61380.0415", " 61379.0415") if "jour" in c else p.replace(" 61380.0415", " 61380.0208")
            self.attendu(nom, "resultat_refuse", controle, p=p)

    def mauvaises_entrees(self):
        journal = os.path.join(self.sortie, "journal.txt")
        for nom, code, f, t in (
                ("demande absente", "demande_invalide", "demande.json", None), ("demande vide", "demande_invalide", "demande.json", "{}"),
                ("champ en trop", "demande_invalide", "demande.json", demande(plus=1)),
                ("nom piégé", "demande_invalide", "demande.json", demande(antenne="A;touch /tmp/x")),
                ("identifiant piégé", "demande_invalide", "demande.json", demande(id="../x")),
                ("hauteur différente", "demande_invalide", "demande.json", demande(hauteur_m=1.0431)),
                ("antenne différente", "demande_invalide", "demande.json", demande(antenne="LEIAR25.R4")),
                ("mesures absentes", "produit_absent", "mesures.rnx", None), ("mesures vides", "mesures_invalides", "mesures.rnx", ""),
                ("mesures liées", "mesures_invalides", "mesures.rnx", ("/etc/hostname",)),
                ("mesures courtes", "trop_court", "mesures.rnx", rinex(239)),
                ("une seule bande", "mesures_invalides", "mesures.rnx", rinex(types_g="C1C L1C")),
                ("999 types", "mesures_invalides", "mesures.rnx", rinex(types_g=" ".join(["C1C"] * 999), corps="")),
                ("ligne sans fin", "mesures_invalides", "mesures.rnx", rinex(corps="> 2026" + " " * 200000)),
                ("999 satellites", "mesures_invalides", "mesures.rnx", rinex(corps="> 2026 12 06 00 00  0.0000000  0999\n")),
                ("octets nuls", "mesures_invalides", "mesures.rnx", rinex().replace("G01", "G\0" + "1")),
                ("commande dans les mesures", "mesures_invalides", "mesures.rnx", rinex().replace("G02", "$(i")),
                ("éphémérides absentes", "produit_absent", "ephemerides.rnx", None),
                ("éphémérides coupées", "produit_invalide", "ephemerides.rnx", ephemerides()[:-200]),
                ("peu d'éphémérides", "produit_invalide", "ephemerides.rnx", ephemerides(4)),
                ("orbites absentes", "produit_absent", "orbites.sp3", None),
                ("orbites d'un autre jour", "produit_invalide", "orbites.sp3", orbites("2026 12  7")),
                ("orbites d'un autre repère", "produit_invalide", "orbites.sp3", orbites(repere="WGS84")),
                ("orbites coupées", "produit_invalide", "orbites.sp3", orbites()[:-900]),
                ("horloges absentes", "produit_absent", "horloges.clk", None),
                ("horloges coupées", "produit_invalide", "horloges.clk", horloges(heures=(0, 12))),
                ("horloges d'un autre centre", "produit_invalide", "horloges.clk", horloges(centre="XXX")),
                ("table piégée", "produit_invalide", "horloges.clk", horloges(table="IGS20_../x")),
                ("biais absents", "produit_absent", "biais.bia", None),
                ("biais sans phase", "produit_invalide", "biais.bia", biais(False)),
                ("biais d'un autre jour", "produit_invalide", "biais.bia", biais(debut="2026:339:00000")),
                ("rotation absente", "produit_absent", "rotation.erp", None),
                ("rotation d'un autre jour", "produit_invalide", "rotation.erp", rotation(61390)),
                ("page web à la place", "produit_invalide", "rotation.erp", "<html>404</html>"),
                ("table d'antennes absente", "produit_absent", "antennes.atx", None),
                ("antenne sans étalonnage", "antenne_non_etalonnee", "antennes.atx", antennes((("LEIAR25.R4      LEIT", 60),))),
                ("étalonnage nul", "antenne_non_etalonnee", "antennes.atx", antennes(((NOM, 0),))),
                ("table d'antennes coupée", "produit_invalide", "antennes.atx", antennes()[:-200]),
                ("marée illisible", "produit_invalide", "maree.blq", "rien")):
            if os.path.exists(journal):
                os.unlink(journal)
            self.attendu(nom, code, fichier=f if code in ("produit_absent", "produit_invalide") else None, fichiers=entrees(**{f: t}),
                         mode="echo LANCE; ecrire")
            self.verifier("LANCE" not in self.journal(), f"{nom} : PRIDE lancé malgré le refus")

    def moteurs(self):
        self.attendu("PRIDE absent", "moteur_absent", moteur=os.path.join(self.d, "rien"))
        for f in ("bin/lsq", "table/gpt3_1.grd", "outils/otl"):
            os.unlink(os.path.join(self.moteur, f))
            self.attendu(f"{f} absent", "moteur_incomplet")
            self.faire_moteur()
        self.poser("table/config_template", "Table directory = x\n")
        self.attendu("réglages inconnus", "moteur_incomplet")
        self.faire_moteur()

    def pannes(self):
        self.attendu("mémoire dépassée", "memoire_insuffisante", mode="python3 -c 'import time; a = b\"x\" * (700 << 20); time.sleep(20)'; ecrire")
        self.attendu("mémoire réservée sans être occupée", "ok", mode="python3 -c 'import mmap, time; a = mmap.mmap(-1, 800 << 20); time.sleep(2)' && ecrire")
        r = self.attendu("adresses dépassées", "calcul_echoue", mode="python3 -c 'bytearray(1400 << 20)' && ecrire")
        self.verifier("MemoryError" in self.journal(), f"limite d'adresses atteinte {r}")
        self.attendu("processus laissés", "ok", mode="setsid sleep 9871 & (setsid sleep 9871 &) ; ecrire")
        self.verifier(self.vivants("9871") == 0, "processus sortis du groupe arrêtés")
        self.poser("mode", "setsid sleep 9872 & touch \"$HOME/../../pret\"; sleep 9872; ecrire")
        pret = os.path.join(self.sortie, "pret")
        for nom, arret, code in (("fichier d'arrêt", "fichier", "arrete"), ("service arrêté", signal.SIGTERM, "arrete"),
                                 ("arrêt brutal", signal.SIGKILL, None)):
            e = self.entree(entrees())
            c = self.commande(e)
            for _ in range(600):
                if os.path.exists(pret):
                    break
                time.sleep(0.1)
            self.verifier(not os.path.exists(os.path.join(self.sortie, "resultat.json")),
                          f"{nom} : la réponse précédente ne peut pas resservir")
            self.verifier(self.vivants("9872") == 2, f"{nom} : calcul en cours")
            d = self.commande(e)
            d.communicate(timeout=60)
            self.verifier(d.returncode == 1 and self.vivants("9872") == 2, "second lancement refusé, le premier continue")
            if arret == "fichier":
                with open(os.path.join(e, "arret"), "w", encoding="utf-8"):
                    pass
            else:
                c.send_signal(arret)
            debut = time.monotonic()
            c.communicate(timeout=60)
            time.sleep(0.5)
            if arret == signal.SIGKILL and not self.espaces:
                # Sans espace de noms, c'est systemd qui arrête le groupe (KillMode=control-group) : ici, le banc.
                subprocess.run(["pkill", "-KILL", "-u", str(COMPTE), "-f", "^sleep 9872$"], check=False)
                time.sleep(0.5)
            self.verifier(time.monotonic() - debut < 10 and self.vivants("9872") == 0, f"{nom} : tout est arrêté")
            if code:
                self.verifier(self.reponse()["code"] == code, f"{nom} : {self.reponse()}")
            os.unlink(pret)
        self.attendu("calcul après un arrêt brutal", "ok")
        os.symlink(self.moteur, os.path.join(self.sortie, "travail"))
        self.attendu("lien à la place du dossier de travail", "ok")
        self.verifier(os.path.exists(os.path.join(self.moteur, "bin/lsq")), "lien non suivi à l'effacement")
        if os.getuid() == 0:
            avant, self.avant = self.avant, []
            self.attendu("lancé par root", "isolement_impossible")
            self.avant = avant


def graines(dossier):
    g = {"mesures": rinex(3), "ephemerides": ephemerides(), "orbites": orbites(), "horloges": horloges(), "biais": biais(), "rotation": rotation(),
         "antennes": antennes(), "maree": maree("BASE"), "pos": pos(), "demande": demande(), "reponse": json.dumps({
             "version": 1, "id": "essai", "code": "ok", "jour": JOUR, "antenne": NOM, "hauteur_m": H, "ecef_m": XYZ, "point": "repere_sol",
             "repere": "ITRF2020", "debut_mjd": 61380.0, "fin_mjd": 61380.9, "gps_seul": False, "sans_maree": False, "sans_radome": False})}
    for n, t in g.items():
        os.makedirs(os.path.join(dossier, n), exist_ok=True)
        with open(os.path.join(dossier, n, "bon"), "w", encoding="utf-8") as f:
            f.write(t)


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "--graines":
        graines(sys.argv[2])
        return 0
    if len(sys.argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    if os.getuid() != 0 and subprocess.run(["unshare", "--user", "--net", "true"], capture_output=True, check=False).returncode != 0:
        os.execvp("sudo", ["sudo", "-n", sys.executable, "-I", *sys.argv])
    b = Banc(sys.argv[1])
    try:
        b.bons()
        b.mauvais_resultats()
        b.mauvaises_entrees()
        b.moteurs()
        b.pannes()
    finally:
        shutil.rmtree(b.d, ignore_errors=True)
    print(f"second calcul, faux PRIDE : {b.ok} vérifications, {b.ko} échec(s)")
    return 1 if b.ko else 0


if __name__ == "__main__":
    sys.exit(main())

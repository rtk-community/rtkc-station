#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Installation complète de la Station sans réseau, pare-feu compris, puis alertes du pare-feu.

Le vrai install.sh, avec les fichiers d'un paquet et --binary, est lancé en root dans un système
jetable : couche en mémoire posée sur « / » (overlayfs), espace réseau privé sans sortie, comptes et
unités écrits dans la couche. Rien n'est installé sur la machine d'essai. Seuls systemctl (il note ce
qu'on lui demande), journalctl et curl (il note chaque appel et ne rend que les fichiers d'un dossier)
sont remplacés. Un paquet publié sans l'outil du pare-feu, signé par une clé jetable, est aussi demandé
en ligne : refusé, machine inchangée. Tout est effacé à la fin.

À lancer en root (sinon l'essai échoue, il n'est pas sauté) :
    sudo python3 -I deploy/station/test-install-hors-ligne.py <rtkc-station>"""
import base64
import hashlib
import json
import os
import pathlib
import pwd
import re
import shutil
import socket
import stat
import subprocess
import sys
import tempfile
import time
import unittest
import urllib.request

DEDANS = "RTKC_ESSAI_HORS_LIGNE"
PAQUET = pathlib.Path("/tmp/paquet")
ETC = pathlib.Path("/etc/rtkc-station")
OUTIL = pathlib.Path("/usr/local/sbin/rtkc-pare-feu")
COUCHE = "/tmp/couche"   # couche du dessus, vue du dedans
EN_MEMOIRE = ("tmp", "run", "etc/rtkc", "etc/rtkc-station", "var/lib/rtkc", "var/lib/rtkc-station", "usr/local")
FAUX = {
    "systemctl": r"""#!/bin/bash
S=/tmp/services; c=$1; shift; echo "$c $*" >> /tmp/appels
for u in "$@"; do case "$u" in -*) continue ;; esac; u=${u%.service}
  case "$c" in
    is-*) [ -e "$S/$u" ] || exit 1 ;;
    enable) : > "$S/$u" ;;
    disable) rm -f -- "$S/$u" ;;
  esac
done
exit 0
""",
    "apt-get": "#!/bin/sh\nexit 100\n",
    "journalctl": "#!/bin/sh\ncat /tmp/journal-noyau 2>/dev/null\nexit 0\n",
    # « curl … -o <fichier> <adresse> » : rend /tmp/publie/<nom> s'il existe.
    "curl": """#!/bin/bash
echo "$*" >> /tmp/telechargements
while [ $# -gt 1 ]; do [ "$1" != -o ] || s=$2; shift; done
[ -f "/tmp/publie/${1##*/}" ] && cp -- "/tmp/publie/${1##*/}" "$s" || exit 7
""",
}


def monter(*a):
    subprocess.run(["mount", *a], check=True)


def preparer():
    """Dans les espaces privés : le système jetable, puis la suite de l'essai dedans (chroot)."""
    t = pathlib.Path(sys.argv[2])
    programme, depot = pathlib.Path(sys.argv[1]).resolve(), pathlib.Path(__file__).resolve().parents[2]
    subprocess.run(["mount", "--make-rprivate", "/"], check=True)
    monter("-t", "tmpfs", "tmpfs", str(t))
    for d in ("haut", "travail", "racine"):
        (t / d).mkdir()
    t.chmod(0o755)
    r = t / "racine"
    monter("-t", "overlay", "overlay", "-o", f"lowerdir=/,upperdir={t}/haut,workdir={t}/travail", str(r))
    monter("--rbind", "/dev", str(r / "dev"))
    monter("-t", "proc", "proc", str(r / "proc"))
    for d in EN_MEMOIRE:
        (r / d).mkdir(parents=True, exist_ok=True)
        monter("-t", "tmpfs", "tmpfs", str(r / d))
        (r / d).chmod(0o1777 if d == "tmp" else 0o755)
    for d in ("run/systemd/system", "usr/local/bin", "usr/local/sbin", "etc/systemd/system", "tmp/services", "tmp/paquet",
              COUCHE[1:]):
        (r / d).mkdir(parents=True, exist_ok=True)
    monter("--bind", str(t / "haut"), str(r / COUCHE[1:]))
    p = r / "tmp/paquet"
    for f in ("deploy/station/install.sh", "deploy/station/station-launcher.sh", "deploy/station/rtkc-station.service",
              "deploy/pare-feu/rtkc-pare-feu"):
        shutil.copy2(depot / f, p)
    shutil.copy2(programme, p / "rtkc-station")
    shutil.copy2(__file__, r / "tmp/essai.py")
    for nom, texte in FAUX.items():
        (r / "usr/local/bin" / nom).write_text(texte)
        (r / "usr/local/bin" / nom).chmod(0o755)
    env = {"PATH": "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", "LC_ALL": "C.UTF-8", "HOME": "/root",
           DEDANS: "installe"}
    sys.exit(subprocess.run(["chroot", str(r), "python3", "-I", "/tmp/essai.py"], env=env).returncode)


def etat():
    """Tout ce qui a été écrit dans le système jetable : chemin, droits, propriétaire, taille, date.

    La couche du dessus reçoit chaque fichier créé, changé ou effacé, où qu'il soit ; les dossiers en
    mémoire posés par-dessus sont lus à part. La machine d'essai, elle, peut bouger sans fausser l'essai."""
    vu = {}
    for d in (COUCHE, *("/" + d for d in EN_MEMOIRE if d != "tmp")):
        for racine, dossiers, fichiers in os.walk(d):
            for p in [racine] + [os.path.join(racine, n) for n in dossiers + fichiers]:
                s = os.lstat(p)
                vu[p] = (s.st_mode, s.st_uid, s.st_gid, s.st_size, s.st_mtime_ns)
    return vu


def publier(version):
    """Paquet publié sans l'outil du pare-feu, signé par une clé jetable ; install.sh qui porte cette clé."""
    d, cle = pathlib.Path("/tmp/publie"), "/tmp/cle.pem"
    machine = {"aarch64": "aarch64-unknown-linux-musl", "x86_64": "x86_64-unknown-linux-musl"}.get(
        os.uname().machine, "armv7-unknown-linux-musleabihf")
    nom = f"rtkc-station-c-{version}-{machine}"
    (d / nom).mkdir(parents=True)
    for f in ("rtkc-station", "station-launcher.sh", "install.sh", "rtkc-station.service"):
        shutil.copy2(PAQUET / f, d / nom)
    subprocess.run(["tar", "-czf", f"{nom}.tar.gz", nom], cwd=d, check=True)
    shutil.rmtree(d / nom)
    (d / "SHA256SUMS").write_text(f"{hashlib.sha256((d / f'{nom}.tar.gz').read_bytes()).hexdigest()}  {nom}.tar.gz\n")
    subprocess.run(["openssl", "genpkey", "-algorithm", "ed25519", "-out", cle], check=True, capture_output=True)
    subprocess.run(["openssl", "pkeyutl", "-sign", "-inkey", cle, "-rawin", "-in", d / "SHA256SUMS", "-out", "/tmp/sig"], check=True)
    publique = subprocess.run(["openssl", "pkey", "-in", cle, "-pubout", "-outform", "DER"], check=True, capture_output=True).stdout[-32:]
    (d / "SHA256SUMS.sig").write_text("ed25519:" + base64.b64encode(pathlib.Path("/tmp/sig").read_bytes()).decode() + "\n")
    texte, n = re.subn(r'(?m)^CLE_PUBLICATION=.*$', f'CLE_PUBLICATION="ed25519:{base64.b64encode(publique).decode()}"',
                       (PAQUET / "install.sh").read_text())
    assert n == 1
    script = pathlib.Path("/tmp/seul/install.sh")   # seul, comme après « curl -O »
    script.parent.mkdir()
    script.write_text(texte)
    return script, nom


def installer(*options):
    return subprocess.run(["bash", str(PAQUET / "install.sh"), "--binary", str(PAQUET / "rtkc-station"), "--yes", *options],
                          cwd="/", stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=300,
                          env={**os.environ, "NO_FW": "1"})   # seule l'option --sans-pare-feu retire le pare-feu


class HorsLigne(unittest.TestCase):
    """Ordre des essais : refus d'abord (rien n'est posé), puis installation, puis surveillance."""

    @classmethod
    def setUpClass(cls):
        for ip in ("192.0.2.1", "1.1.1.1"):
            with socket.socket() as s:
                s.settimeout(2)
                assert s.connect_ex((ip, 443)) != 0, "réseau joignable : essai refusé"

    def rien_telecharge(self):
        self.assertFalse(pathlib.Path("/tmp/telechargements").exists(), "aucun téléchargement")

    def inchangee(self, avant):
        apres = etat()
        self.assertEqual({c for c in avant.keys() | apres.keys() if avant.get(c) != apres.get(c)}, set(), "machine changée")

    def test_1_outil_absent_ou_different(self):
        avant = etat()
        outil, garde = PAQUET / "rtkc-pare-feu", pathlib.Path("/tmp/garde")
        shutil.move(outil, garde)
        self.addCleanup(shutil.move, garde, outil)
        for texte, dit in ((None, "outil du pare-feu introuvable"), ("#!/bin/sh\n", "outil du pare-feu refusé")):
            if texte:
                outil.write_text(texte)
            p = installer()
            self.assertNotEqual(p.returncode, 0, p.stdout)
            self.assertIn(dit, p.stderr)
            self.assertFalse(pathlib.Path("/usr/local/bin/rtkc-station").exists() or OUTIL.exists() or list(ETC.iterdir()))
            self.assertRaises(KeyError, pwd.getpwnam, "rtkc")
            self.inchangee(avant)
        self.rien_telecharge()

    def test_1_paquet_publie_sans_outil(self):
        """Version d'avant la livraison de l'outil : la bonne adresse est donnée, la machine ne change pas."""
        script, nom = publier("1.0.0-rc.2")
        avant = etat()
        p = subprocess.run(["bash", str(script), "--version", "1.0.0-rc.2", "--yes"], cwd="/", stdin=subprocess.DEVNULL,
                           capture_output=True, text=True, timeout=300)
        self.assertNotEqual(p.returncode, 0, p.stdout)
        self.assertIn("signature de publication vérifiée", p.stdout, p.stderr)
        self.assertIn("Chaque version s'installe avec son propre script", p.stderr)
        self.assertIn("/raw/v1.0.0-rc.2/deploy/station/install.sh", p.stderr)
        self.inchangee(avant)
        self.assertRaises(KeyError, pwd.getpwnam, "rtkc")
        appels = pathlib.Path("/tmp/appels").read_text().splitlines()
        self.assertEqual([a for a in appels if not a.startswith("is-")], [], "aucun service touché")
        telechargements = pathlib.Path("/tmp/telechargements")
        self.assertEqual([t.split("/")[-1] for t in telechargements.read_text().splitlines()],
                         [f"{nom}.tar.gz", "SHA256SUMS", "SHA256SUMS.sig"])
        telechargements.unlink()

    def test_2_installation_complete(self):
        p = installer()
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.rien_telecharge()
        self.assertIn("en service", p.stdout)
        attendu = hashlib.sha256((PAQUET / "rtkc-pare-feu").read_bytes()).hexdigest()
        self.assertEqual(hashlib.sha256(OUTIL.read_bytes()).hexdigest(), attendu, "outil du paquet posé")
        s = OUTIL.stat()
        self.assertEqual((s.st_uid, stat.S_IMODE(s.st_mode)), (0, 0o755))
        for u in ("rtkc-station.service", "rtkc-pare-feu.service", "rtkc-pare-feu-surveiller.timer"):
            self.assertTrue((pathlib.Path("/etc/systemd/system") / u).is_file(), u)
        self.assertEqual(ETC.stat().st_uid, pwd.getpwnam("rtkc").pw_uid)
        appels = pathlib.Path("/tmp/appels").read_text().splitlines()
        self.assertIn("restart rtkc-station", appels)

    def test_3_station_en_marche(self):
        """Le service posé démarre sous son compte et répond ; il crée ses réglages."""
        unite = pathlib.Path("/etc/systemd/system/rtkc-station.service").read_text()
        lancement = next(l for l in unite.splitlines() if l.startswith("ExecStart=")).split("=", 1)[1].split()
        with open("/tmp/station.log", "wb") as journal:
            p = subprocess.Popen(["runuser", "-u", "rtkc", "--", "env", f"STATION_CONFIG={ETC}/station.toml", "STATION_LISTEN=127.0.0.1:8080",
                                  "STATION_BASE_DIR=/var/lib/rtkc-station", *lancement], cwd="/", stdout=journal, stderr=journal)
        try:
            fin = time.monotonic() + 60
            while True:
                try:
                    with urllib.request.urlopen("http://127.0.0.1:8080/health", timeout=5) as rep:
                        self.assertEqual(rep.status, 200)
                    break
                except OSError:
                    self.assertTrue(p.poll() is None and time.monotonic() < fin, pathlib.Path("/tmp/station.log").read_text())
                    time.sleep(.1)
        finally:
            p.terminate()
            p.wait(timeout=60)
        self.assertTrue((ETC / "station.toml").is_file())

    def test_4_mise_a_jour_garde_le_pare_feu(self):
        """Pare-feu déjà gardé : règles renouvelées sans question ni réseau, réglages inchangés."""
        subprocess.run(["systemctl", "enable", "rtkc-pare-feu.service"], check=True)
        reglages = (ETC / "station.toml").read_bytes()
        p = installer()
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertIn("déjà en service, gardé", p.stdout)
        self.assertNotIn("non renouvelé", p.stderr)
        self.assertEqual((ETC / "station.toml").read_bytes(), reglages)
        chargees = subprocess.run(["nft", "list", "table", "inet", "rtkc"], capture_output=True, text=True)
        self.assertIn("policy drop", chargees.stdout, chargees.stderr)
        self.rien_telecharge()

    def test_5_alertes_du_pare_feu(self):
        """L'alerte va dans le journal de la Station, au compte de la Station, jamais ailleurs."""
        journal, ailleurs = ETC / "journal-etats.jsonl", pathlib.Path("/tmp/ailleurs")
        journal.unlink(missing_ok=True)
        pathlib.Path("/tmp/journal-noyau").write_text(
            "rtkc-balayage-lan IN=eth0 OUT= SRC=192.0.2.70 DST=192.0.2.7 PROTO=TCP SPT=1 DPT=21 SYN\n")

        def surveiller():
            # État neuf à chaque passage : une adresse déjà signalée se tait pendant une heure.
            pathlib.Path("/var/lib/rtkc/pare-feu-surveillance.json").unlink(missing_ok=True)
            p = subprocess.run([str(OUTIL), "--station", str(ETC / "station.toml"), "surveiller"], capture_output=True,
                               text=True, timeout=60)
            self.assertEqual(p.returncode, 0, p.stderr)

        for existe in (True, False):
            if existe:
                ailleurs.write_text("autre\n")
            journal.symlink_to(ailleurs)
            surveiller()
            self.assertEqual(ailleurs.read_text() if ailleurs.exists() else None, "autre\n" if existe else None)
            journal.unlink()
            ailleurs.unlink(missing_ok=True)
        surveiller()
        self.assertIn("192.0.2.70", json.loads(journal.read_text())["reason"])
        self.assertEqual(journal.stat().st_uid, pwd.getpwnam("rtkc").pw_uid)

    def test_6_sans_nftables(self):
        """nftables absent et pas de réseau : la Station s'installe, le script dit comment poser le pare-feu."""
        nft = pathlib.Path(shutil.which("nft"))
        cache = nft.with_name("nft-mis-de-cote")
        nft.rename(cache)
        self.addCleanup(cache.rename, nft)
        for garde in ("enable", "disable"):
            subprocess.run(["systemctl", garde, "rtkc-pare-feu.service"], check=True)
            OUTIL.unlink(missing_ok=True)
            p = installer()
            self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
            self.assertIn("en service", p.stdout)
            self.assertIn("pare-feu non posé, car nftables manque", p.stderr)
            self.assertIn("sudo apt install nftables", p.stderr)
            self.assertNotIn("Traceback", p.stderr)
            self.assertTrue(OUTIL.is_file(), "outil prêt pour plus tard")
        self.rien_telecharge()


    def test_7_reprise_dossier_prive(self):
        """Le dossier reste en 0700. L'importeur réel lit une copie éphémère sous rtkc."""
        d = pathlib.Path("/home/essai-prive/rtkbase")
        d.mkdir(mode=0o700, parents=True)
        d.parent.chmod(0o700)
        fichier = d / "settings.conf"
        fichier.write_text("[main]\nposition='48.0 2.0 100.0'\ncom_port='ttyACM0'\n"
                           "com_port_settings='115200:8:n:1'\nreceiver='u-blox_ZED-F9P'\n"
                           "receiver_format='ubx'\nantenna_info='ADVNULLANTENNA'\n")
        fichier.chmod(0o600)
        self.assertNotEqual(subprocess.run(["runuser", "-u", "rtkc", "--", "test", "-r", fichier]).returncode, 0)
        service = pathlib.Path("/tmp/services/str2str_tcp")
        service.touch()
        curl = pathlib.Path("/usr/local/bin/curl")
        curl.write_text("#!/bin/sh\necho '{\"state\":\"receiving\"}'\n")
        valide = fichier.read_bytes()
        fichier.write_bytes(b"\xff")
        p = installer("--replace-rtkbase", "--sans-pare-feu")
        self.assertNotEqual(p.returncode, 0)
        self.assertTrue(service.is_file())
        self.assertIn("reprise impossible", p.stderr)
        fichier.write_bytes(valide)
        self.assertFalse(list(pathlib.Path("/tmp").glob("reprise-rtkbase.*")))
        p = installer("--replace-rtkbase", "--rtcm-ready", "all", "--sans-pare-feu")
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertFalse(service.exists())
        self.assertIn("ADVNULLANTENNA", (ETC / "station.toml").read_text())
        self.assertEqual(fichier.read_bytes(), valide)
        self.assertEqual(stat.S_IMODE(d.parent.stat().st_mode), 0o700)
        self.assertEqual(stat.S_IMODE(fichier.stat().st_mode), 0o600)
        self.assertFalse(list(pathlib.Path("/tmp").glob("reprise-rtkbase.*")))


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    if os.geteuid() != 0:
        sys.exit("à lancer avec sudo : système jetable (montages, comptes)")
    shutil.which("nft") or sys.exit("nft absent (paquet nftables)")
    with tempfile.TemporaryDirectory() as t:
        env = {**os.environ, DEDANS: "prepare"}
        sys.exit(subprocess.run(["unshare", "--mount", "--net", "--pid", "--fork", sys.executable, "-I", __file__, sys.argv[1], t],
                                env=env).returncode)


if os.environ.get(DEDANS) == "prepare":
    subprocess.run(["ip", "link", "set", "lo", "up"], check=True)
    preparer()
elif os.environ.get(DEDANS) == "installe":
    unittest.main(verbosity=2, failfast=True)
else:
    main()

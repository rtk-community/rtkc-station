#!/usr/bin/env python3
"""install.sh de la Station sous un umask restrictif (umask 077, celui de mettre-a-jour.sh et de
sudo pour un compte qui l'a réglé ainsi).

Défaut trouvé par le banc de la voie A (c_port/station-paquet/banc/voie-a.sh) : install.sh créait
/usr/local/libexec/rtkc avec `mkdir -p`, donc en 0700 sous umask 077 ; le service, qui tourne
sous le compte rtkc, ne pouvait plus traverser le dossier du lanceur (« Permission denied ») et
ne démarrait plus. Les dossiers et fichiers que lisent le compte du service ou systemd ont
maintenant des droits explicites, quel que soit l'umask de celui qui lance install.sh.

L'essai rejoue la vraie partie « 5. Service » d'install.sh (de son en-tête à
`systemctl daemon-reload`), chemins du système déplacés sous un dossier temporaire, commandes
privilégiées remplacées (runuser, systemctl, chown), sans root ni systemd.
Usage : python3 -I deploy/station/test-install-umask.py"""
import os
import pathlib
import stat
import subprocess
import tempfile
import unittest

ICI = pathlib.Path(__file__).resolve().parent
INSTALL = (ICI / "install.sh").read_text(encoding="utf-8")

DEBUT = "# --- 5. Service "
FIN = "systemctl daemon-reload\n"

ENTETE = r"""set -euo pipefail
R="$1"
BIN=rtkc-station
ETC="$R/etc/rtkc-station"
VAR="$R/var/lib/rtkc-station"
UNIT="$R/etc/systemd/system/rtkc-station.service"
OS_STATUS="$R/var/lib/rtkc-station-os"
LISTEN=0.0.0.0:8080
# Ancien préfixe des unités (nom protégé de la marque, gardé tel quel dans la copie publiée).
RTKC_ANCIEN_PREFIXE=millipede
warn() { echo "attention : $*" >&2; }
say() { :; }
runuser() { [ "$1" = -u ] && [ "$3" = -- ] || exit 99; shift 3; "$@"; }
systemctl() { :; }
curl() { return 1; }
# install -o/-g : comptes absents ici (sans root) ; les droits demandés restent appliqués.
install() {
  local a=()
  while [ $# -gt 0 ]; do
    case "$1" in -o|-g) shift 2 ;; *) a+=("$1"); shift ;; esac
  done
  command install "${a[@]}"
}
"""


def partie_service(texte=INSTALL):
    i = texte.index(DEBUT)
    j = texte.index(FIN, i) + len(FIN)
    bloc = texte[i:j]
    for chemin in ("/usr/local/libexec", "/etc/systemd/system", "/var/lib/rtkc-station-os",
                   "/var/lib/rtkc-station-os"):
        bloc = bloc.replace(chemin, "$R" + chemin)
    return bloc


def droits(p):
    return stat.S_IMODE(os.lstat(p).st_mode)


class InstallSousUmask077(unittest.TestCase):
    def lancer(self, umask):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        r = pathlib.Path(d.name) / "racine"
        # Système de départ : /usr/local et /etc/systemd/system existent, pas /usr/local/libexec
        # (absent d'une Debian neuve).
        for p in ("usr/local/bin", "etc/systemd/system", "etc/rtkc-station", "var/lib/rtkc-station"):
            (r / p).mkdir(parents=True)
            (r / p).chmod(0o755)
        paquet = pathlib.Path(d.name) / "paquet"
        paquet.mkdir()
        for f in ("station-launcher.sh", "rtkc-station.service"):
            (paquet / f).write_bytes((ICI / f).read_bytes())
        script = ENTETE + f"umask {umask:03o}\n" + partie_service()
        p = subprocess.run(["bash", "-c", script, "essai", str(r)], cwd=paquet, capture_output=True, text=True,
                           timeout=60)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        return r

    def verifier(self, r, quoi):
        libexec = r / "usr/local/libexec"
        lanceur = libexec / "rtkc/station-launcher.sh"
        attendu = {
            libexec: 0o755,
            libexec / "rtkc": 0o755,
            lanceur: 0o755,
            libexec / "rtkc/station-request.py": 0o644,
            libexec / "rtkc/station-power.sh": 0o755,
            libexec / "rtkc/station-os.sh": 0o755,
            r / "etc/systemd/system/rtkc-station.service": 0o644,
            r / "etc/systemd/system/rtkc-station.service.d": 0o755,
            r / "etc/systemd/system/rtkc-station.service.d/listen.conf": 0o644,
        }
        for nom in ("power.path", "power.service", "os.path", "os.service"):
            attendu[r / f"etc/systemd/system/rtkc-station-{nom}"] = 0o644
        for p, m in attendu.items():
            self.assertTrue(p.exists(), f"{quoi} : {p.relative_to(r)} absent")
            self.assertEqual(droits(p), m, f"{quoi} : {p.relative_to(r)} en {droits(p):04o}, attendu {m:04o}")
        # Le compte du service (ni propriétaire ni groupe) traverse chaque dossier jusqu'au lanceur
        # et l'exécute : c'est ce qui manquait (« Permission denied »).
        p = lanceur
        while p != r:
            bit = stat.S_IXOTH if p.is_dir() or p == lanceur else stat.S_IROTH
            self.assertTrue(os.lstat(p).st_mode & bit, f"{quoi} : {p.relative_to(r)} fermé aux autres comptes")
            p = p.parent
        unite = (r / "etc/systemd/system/rtkc-station.service").read_text(encoding="utf-8")
        self.assertIn("ExecStart=" + str(lanceur) + " /usr/local/bin/rtkc-station", unite,
                      f"{quoi} : le service passe par le lanceur")

    def test_umask_077(self):
        self.verifier(self.lancer(0o077), "umask 077")

    def test_umask_027(self):
        self.verifier(self.lancer(0o027), "umask 027")

    def test_umask_022_inchange(self):
        self.verifier(self.lancer(0o022), "umask 022")

    def test_dossier_deja_ferme_rouvert(self):
        """Une installation d'avant, faite sous umask 077, a laissé le dossier du lanceur en 0700 :
        la réinstallation (mise à jour, voie A) le remet en 0755."""
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        r = self.lancer(0o077)
        for p in (r / "usr/local/libexec", r / "usr/local/libexec/rtkc",
                  r / "etc/systemd/system/rtkc-station.service.d"):
            p.chmod(0o700)
        paquet = pathlib.Path(d.name)
        for f in ("station-launcher.sh", "rtkc-station.service"):
            (paquet / f).write_bytes((ICI / f).read_bytes())
        script = ENTETE + "umask 077\n" + partie_service()
        p = subprocess.run(["bash", "-c", script, "essai", str(r)], cwd=paquet, capture_output=True, text=True,
                           timeout=60)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.verifier(r, "réinstallation sur un dossier fermé")


class PaquetRenomme(unittest.TestCase):
    """Paquet renommé par la marque (rtkc-station) : ancien et nouveau noms se confondent. Aucune
    unité ne doit être son propre alias (systemd le refuse), et chaque unité est posée."""

    def test_aucun_alias_de_soi(self):
        with tempfile.TemporaryDirectory() as d:
            paquet = pathlib.Path(d) / "paquet"
            paquet.mkdir()
            for f in ("install.sh", "station-launcher.sh", "rtkc-station.service"):
                (paquet / f).write_bytes((ICI / f).read_bytes())
            marque = ICI.parents[1] / "tools/marque/marque.py"
            if marque.exists():
                subprocess.run(["python3", "-I", str(marque), "appliquer", str(paquet)], check=True, capture_output=True)
            else:
                # Copie publiée (rtkc-station) : l'export a déjà appliqué la marque et n'emporte pas
                # l'outil ; les fichiers copiés sont donc déjà ceux du paquet renommé.
                self.assertTrue((ICI / "rtkc-station.service").exists(),
                                "ni outil de marque, ni paquet déjà renommé : arbre inattendu")
            texte = (paquet / "install.sh").read_text(encoding="utf-8")
            r = pathlib.Path(d) / "racine"
            for q in ("usr/local/bin", "etc/systemd/system", "etc/rtkc-station", "var/lib/rtkc-station"):
                (r / q).mkdir(parents=True)
            entete = (ENTETE.replace("BIN=rtkc-station", "BIN=rtkc-station")
                      .replace("/etc/rtkc-station", "/etc/rtkc-station")
                      .replace("/var/lib/rtkc-station", "/var/lib/rtkc-station")
                      .replace("rtkc-station.service", "rtkc-station.service"))
            p = subprocess.run(["bash", "-c", entete + "umask 077\n" + partie_service(texte), "essai", str(r)],
                               cwd=paquet, capture_output=True, text=True, timeout=60)
            self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
            unites = sorted((r / "etc/systemd/system").glob("*.*"))
            noms = [u.name for u in unites if u.is_file()]
            for n in ("rtkc-station.service", "rtkc-station-power.path", "rtkc-station-power.service",
                      "rtkc-station-os.path", "rtkc-station-os.service"):
                self.assertIn(n, noms)
            for u in unites:
                if u.is_file():
                    self.assertNotIn(f"Alias={u.name}\n", u.read_text(encoding="utf-8") + "\n",
                                     f"{u.name} est son propre alias")
                    self.assertEqual(droits(u), 0o644, u.name)


if __name__ == "__main__":
    unittest.main()

#!/usr/bin/env python3
"""Copie publiée (rtkc-station) lancée sur une Station d'avant le renommage (deploy/station/install.sh,
« 0. Reprise d'une Station d'avant le renommage »).

Défaut : la marque (tools/marque) rendait les anciens noms égaux aux nouveaux. La copie installait
une Station neuve à côté de l'ancienne (dossiers /etc et /var/lib neufs, configuration vide) et
laissait l'ancienne unité activée et en service ; la nouvelle unité était même écrite à travers
l'alias de l'ancienne. Même défaut que celui du hub vu en service le 20/12/2026.

L'essai prend l'install.sh de la copie (marque appliquée ici, ou fichier déjà renommé dans la copie
exportée), en lance la reprise et la partie « 5. Service » sur une fausse racine qui imite une
Station d'avant le renommage, avec de faux systemctl, usermod, groupmod, getent, runuser et curl
qui notent leurs appels. Sans root ni systemd.
Usage : python3 -I deploy/station/test-reprise-ancienne.py"""
import os
import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest

ICI = pathlib.Path(__file__).resolve().parent
MARQUE = ICI.parents[1] / "tools/marque/marque.py"
# Ancien préfixe, écrit en deux morceaux : la marque de la copie ne le renomme pas ici.
ANCIEN = "milli" + "pede"

FAUX = r"""
say() { echo "== $*"; }
warn() { echo "!! $*" >&2; }
die() { echo "xx $*" >&2; exit 1; }
confirm() { return 0; }
J="$R/appels.log"
note() { echo "$*" >> "$J"; }
systemctl() {
  note "systemctl $*"
  local q=0 a=()
  for x in "$@"; do case "$x" in --quiet) q=1 ;; --now|--no-pager) ;; *.*|is-active|is-enabled|disable|enable|start|restart|daemon-reload|reset-failed) a+=("$x") ;; *) a+=("$x.service") ;; esac; done
  case "${a[0]}" in
    is-active) [ -e "$R/actifs/${a[1]}" ] ;;
    is-enabled) [ -L "$R/etc/systemd/system/multi-user.target.wants/${a[1]}" ] ;;
    disable) for u in "${a[@]:1}"; do rm -f "$R/actifs/$u" "$R/etc/systemd/system/multi-user.target.wants/$u"; done ;;
    enable) for u in "${a[@]:1}"; do
              [ -e "$R/etc/systemd/system/$u" ] || return 1
              mkdir -p "$R/etc/systemd/system/multi-user.target.wants"
              ln -sfn "../$u" "$R/etc/systemd/system/multi-user.target.wants/$u"
              case " $* " in *" --now "*) touch "$R/actifs/$u" ;; esac
            done ;;
    start|restart) for u in "${a[@]:1}"; do touch "$R/actifs/$u"; done ;;
    *) return 0 ;;
  esac
}
getent() { grep -qx -- "$2" "$R/$1"; }
usermod() {
  note "usermod $*"
  case "$1" in
    -l) grep -qx -- "$3" "$R/passwd" || return 6; sed -i "s/^$3\$/$2/" "$R/passwd" ;;
    -d) ;;
    *) return 2 ;;
  esac
}
groupmod() { note "groupmod $*"; sed -i "s/^$3\$/$2/" "$R/group"; }
runuser() { [ "$1" = -u ] && [ "$3" = -- ] || exit 99; grep -qx -- "$2" "$R/passwd" || exit 98; shift 3; "$@"; }
install() {
  local a=()
  while [ $# -gt 0 ]; do case "$1" in -o|-g) shift 2 ;; *) a+=("$1"); shift ;; esac; done
  command install "${a[@]}"
}
curl() { [ -e "$R/repond" ]; }
sleep() { :; }
journalctl() { :; }
"""


def copie(nom="install.sh"):
    """Texte d'un script de deploy/station tel que la copie publiée le livre."""
    if MARQUE.exists():
        with tempfile.TemporaryDirectory() as d:
            p = pathlib.Path(d) / "deploy/station"
            p.mkdir(parents=True)
            shutil.copy2(ICI / nom, p / nom)
            subprocess.run(["python3", "-I", str(MARQUE), "appliquer", d], check=True, capture_output=True)
            return (p / nom).read_text(encoding="utf-8")
    # Copie exportée : la marque est déjà appliquée et l'outil n'est pas livré.
    assert (ICI / "rtkc-station.service").exists(), "ni outil de marque, ni paquet déjà renommé"
    return (ICI / nom).read_text(encoding="utf-8")


def racine(texte):
    """Chemins du système déplacés sous la fausse racine $R."""
    return re.sub(r'(?<![\w$}./-])/(etc|var/lib|usr/local)/', r'$R/\1/', texte)


def morceau(texte, debut, fin, defaut=""):
    if debut not in texte:
        return defaut
    i = texte.index(debut)
    return texte[i:texte.index(fin, i)]


class Reprise(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.texte = copie()

    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.r = pathlib.Path(d.name) / "racine"
        self.ancienne_station()

    def ecrire(self, rel, texte, mode=0o644):
        p = self.r / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(texte, encoding="utf-8")
        p.chmod(mode)
        return p

    def lien(self, rel, cible):
        p = self.r / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.symlink_to(cible)

    def ancienne_station(self):
        """Station Master d'avant le renommage, installée par l'install.sh du dépôt après le 18/12
        (unité principale à l'ancien nom avec l'alias rtkc-station, unité de redémarrage au nouveau
        nom avec l'alias de l'ancien) ; unité système d'avant le 18/12 (ancien nom, fichier)."""
        a, s = ANCIEN, "etc/systemd/system"
        self.ecrire(f"{s}/{a}-station.service",
                    f"[Service]\nUser={a}\nEnvironment=STATION_CONFIG=/etc/{a}-station/station.toml\n"
                    f"ExecStart=/usr/local/libexec/{a}/station-launcher.sh /usr/local/bin/{a}-station-master\n"
                    "[Install]\nWantedBy=multi-user.target\nAlias=rtkc-station.service\n")
        self.lien(f"{s}/rtkc-station.service", f"{a}-station.service")
        self.ecrire(f"{s}/{a}-station.service.d/listen.conf", "[Service]\nEnvironment=STATION_LISTEN=0.0.0.0:8081\n")
        self.lien(f"{s}/multi-user.target.wants/{a}-station.service", f"../{a}-station.service")
        self.ecrire(f"{s}/rtkc-station-power.path", f"[Install]\nWantedBy=multi-user.target\nAlias={a}-station-power.path\n")
        self.lien(f"{s}/{a}-station-power.path", "rtkc-station-power.path")
        self.lien(f"{s}/multi-user.target.wants/rtkc-station-power.path", "../rtkc-station-power.path")
        self.ecrire(f"{s}/{a}-station-os.path", "[Install]\nWantedBy=multi-user.target\n")
        self.lien(f"{s}/multi-user.target.wants/{a}-station-os.path", f"../{a}-station-os.path")
        for u in (f"{a}-station.service", "rtkc-station-power.path", f"{a}-station-os.path"):
            self.ecrire(f"actifs/{u}", "")
        # Chemins absolus de la configuration, sous la fausse racine comme les dossiers.
        r = self.r
        self.toml = (f'[api]\nlisten = "0.0.0.0:8081"\n\n[recording]\ndir = "{r}/etc/{a}-station/enregistrements"\n'
                     f'copie = "{r}/var/lib/{a}-station/rtcm/"\nautre = "{r}/var/lib/{a}-station-ailleurs"\n')
        self.ecrire(f"etc/{a}-station/station.toml", self.toml, 0o600)
        self.ecrire(f"etc/{a}-station/secrets/ui-password", "haché\n", 0o600)
        self.ecrire(f"etc/{a}-station/enregistrements/base.ubx", "données\n")
        self.ecrire(f"var/lib/{a}-station/bin/previous.json", "{}\n")
        self.ecrire(f"var/lib/{a}-station-rtkbase/services.before", "str2str_tcp\n")
        self.ecrire(f"var/lib/{a}-station-os/state", "done refresh 1\n")
        self.ecrire(f"usr/local/bin/{a}-station-master", "ancien programme\n", 0o755)
        self.lien("usr/local/bin/rtkc-station", f"{a}-station-master")
        self.ecrire(f"usr/local/libexec/{a}/station-launcher.sh", "#!/bin/sh\n", 0o755)
        self.ecrire("passwd", f"root\n{a}\n")
        self.ecrire("group", f"root\n{a}\n")
        (self.r / "paquet").mkdir()
        for f in ("station-launcher.sh",):
            shutil.copy2(ICI / f, self.r / "paquet" / f)

    def lancer(self, repond=True, sans_reprise=False):
        t = self.texte
        entete = "\n".join(l for l in t.splitlines()
                           if re.match(r"(ETC|VAR|UNIT|STATE_DIR|OS_STATUS|COMPTE|LIBEXEC)=", l))
        reprise = morceau(t, "# --- 0. Reprise d'une Station", "# --- fin de la reprise")
        service = morceau(t, "# --- 5. Service ", "# --- 5 bis.")
        script = ("set -euo pipefail\nR=\"$1\"\n" + racine(entete) + "\n" + FAUX
                  + "EDITION=''; LISTEN=0.0.0.0:8080; LISTEN_DONNE=0; YES=1; SANS_REPRISE=%d\n" % int(sans_reprise)
                  + racine(reprise) + "\n"
                  + "if type ancienne_station_controler >/dev/null 2>&1; then ancienne_station_controler; fi\n"
                  + "case \"${EDITION:-station}\" in master) BIN=rtkc-station-master ;; *) BIN=rtkc-station ;; esac\n"
                  + "TMP=\"$(mktemp -d)\"; trap 'rm -rf \"$TMP\"' EXIT\n"
                  + "if type ancienne_station_reprendre >/dev/null 2>&1; then ancienne_station_reprendre; fi\n"
                  # 3. Compte et dossiers (ce qui compte ici) : les dossiers repris sont gardés.
                  + "grep -qx rtkc \"$R/passwd\" || echo rtkc >> \"$R/passwd\"\n"
                  + "install -d -m 0750 \"$ETC\" \"$VAR\"\ninstall -d \"$R/usr/local/bin\"\n"
                  # install -m (GNU) remplace un lien au lieu d'écrire au travers.
                  + "rm -f \"$R/usr/local/bin/$BIN\"; echo 'programme rtkc' > \"$R/usr/local/bin/$BIN\"\n"
                  + racine(service))
        if repond:
            (self.r / "repond").write_text("")
        fichier = self.r / "paquet/install-essai.sh"
        fichier.write_text(script, encoding="utf-8")
        p = subprocess.run(["bash", str(fichier), str(self.r)], capture_output=True, text=True, timeout=60)
        journal = (self.r / "appels.log").read_text().splitlines() if (self.r / "appels.log").exists() else []
        return p, journal

    def systemd(self):
        s = self.r / "etc/systemd/system"
        return sorted(str(p.relative_to(s)) for p in s.rglob("*"))

    def test_reprise(self):
        a = ANCIEN
        p, journal = self.lancer()
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        s = self.r / "etc/systemd/system"
        # Ancienne Station arrêtée et désactivée ; aucune unité ni aucun lien à l'ancien nom.
        self.assertIn(f"systemctl disable --now {a}-station.service", journal)
        self.assertIn(f"systemctl disable --now {a}-station-os.path", journal)
        restes = [n for n in self.systemd() if a in n]
        self.assertEqual(restes, [], "unités de l'ancienne Station restées")
        unite = s / "rtkc-station.service"
        self.assertTrue(unite.is_file() and not unite.is_symlink(), "nouvelle unité : un vrai fichier")
        texte = unite.read_text()
        self.assertIn("/usr/local/bin/rtkc-station-master", texte, "édition Master gardée")
        self.assertNotIn("Alias=rtkc-station.service", texte)
        self.assertIn("STATION_LISTEN=0.0.0.0:8081", (s / "rtkc-station.service.d/listen.conf").read_text(),
                      "adresse de l'interface gardée")
        self.assertTrue((self.r / f"actifs/rtkc-station.service").exists())
        self.assertFalse((self.r / f"actifs/{a}-station.service").exists())
        # Configuration, secrets, données et relevés repris aux nouveaux chemins, sans perte.
        etc = self.r / "etc/rtkc-station"
        self.assertFalse((self.r / f"etc/{a}-station").exists())
        self.assertEqual((etc / "secrets/ui-password").read_text(), "haché\n")
        self.assertEqual((etc / "enregistrements/base.ubx").read_text(), "données\n")
        toml = (etc / "station.toml").read_text()
        self.assertIn(f'dir = "{self.r}/etc/rtkc-station/enregistrements"', toml)
        self.assertIn(f'copie = "{self.r}/var/lib/rtkc-station/rtcm/"', toml)
        self.assertIn(f'autre = "{self.r}/var/lib/{a}-station-ailleurs"', toml, "seuls les dossiers repris changent")
        self.assertEqual((etc / "station.toml").stat().st_mode & 0o777, 0o600)
        for rel in ("var/lib/rtkc-station/bin/previous.json", "var/lib/rtkc-station-rtkbase/services.before",
                    "var/lib/rtkc-station-os/state"):
            self.assertTrue((self.r / rel).exists(), rel)
        # Compte et groupe renommés (même numéro).
        self.assertIn(f"usermod -l rtkc {a}", journal)
        self.assertIn(f"groupmod -n rtkc {a}", journal)
        self.assertEqual((self.r / "passwd").read_text(), "root\nrtkc\n")
        # Anciens fichiers mis de côté dans la sauvegarde.
        sauv = next((self.r / "var/lib/rtkc-station-reprise").iterdir())
        self.assertEqual((sauv / "config/station.toml").read_text(), self.toml)
        self.assertTrue((sauv / f"systemd/{a}-station.service").is_file())
        self.assertTrue((sauv / f"bin/{a}-station-master").is_file())
        self.assertFalse((self.r / f"usr/local/bin/{a}-station-master").exists())
        self.assertFalse((self.r / f"usr/local/libexec/{a}").exists())

    def test_echec_remet_l_ancienne(self):
        """La nouvelle Station ne répond pas : l'ancienne est remise telle qu'elle était."""
        a = ANCIEN
        avant_systemd = self.systemd()
        p, journal = self.lancer(repond=False)
        if "ancienne_station_reprendre" not in self.texte:
            self.fail("aucune reprise dans la copie : " + p.stderr[-300:])
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("reprise interrompue", p.stderr)
        self.assertEqual(self.systemd(), avant_systemd, "unités et liens remis à l'identique")
        self.assertTrue((self.r / "etc/systemd/system/rtkc-station.service").is_symlink())
        self.assertTrue((self.r / f"actifs/{a}-station.service").exists(), "ancienne Station relancée")
        self.assertIn(f"systemctl start {a}-station.service", journal)
        self.assertEqual((self.r / f"etc/{a}-station/station.toml").read_text(), self.toml)
        self.assertFalse((self.r / "etc/rtkc-station").exists())
        self.assertTrue((self.r / f"var/lib/{a}-station-rtkbase/services.before").exists())
        self.assertEqual((self.r / "passwd").read_text(), f"root\n{a}\n")
        self.assertEqual(os.readlink(self.r / "usr/local/bin/rtkc-station"), f"{a}-station-master")
        self.assertTrue((self.r / f"usr/local/bin/{a}-station-master").exists())

    def test_deux_dossiers_refus_sans_changement(self):
        """Ancien et nouveau dossier tous deux remplis : refus avant tout changement."""
        if "ancienne_station_controler" not in self.texte:
            self.fail("aucune reprise dans la copie")
        self.ecrire("etc/rtkc-station/station.toml", "[api]\n")
        avant = self.systemd()
        p, journal = self.lancer()
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("existent tous les deux", p.stderr)
        self.assertEqual(self.systemd(), avant)
        self.assertEqual([j for j in journal if "disable" in j or "usermod" in j], [])

    def test_disque_monte_refus_sans_changement(self):
        """Disque prévu au démarrage dans l'ancien dossier (fstab) : refus avant tout changement
        (renommé, le montage viserait au démarrage un dossier qui n'existe plus)."""
        if "ancienne_station_controler" not in self.texte:
            self.fail("aucune reprise dans la copie")
        self.ecrire("etc/fstab", f"# essai\nUUID=1234 {self.r}/var/lib/{ANCIEN}-station/enregistrements ext4 defaults,nofail 0 2\n")
        avant = self.systemd()
        p, journal = self.lancer()
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("un disque est monté", p.stderr)
        self.assertEqual(self.systemd(), avant)
        self.assertTrue((self.r / f"var/lib/{ANCIEN}-station/bin/previous.json").exists())
        self.assertEqual([j for j in journal if "disable" in j or "usermod" in j], [])

    def voie_a(self):
        """État laissé par la voie A (voie-a.sh installer-neuf) avant son appel d'install.sh :
        ancienne Station arrêtée et désactivée, configuration restaurée sous les nouveaux noms."""
        a, s = ANCIEN, self.r / "etc/systemd/system"
        for u in (f"{a}-station.service", "rtkc-station-power.path", f"{a}-station-os.path"):
            (self.r / f"actifs/{u}").unlink()
            w = s / f"multi-user.target.wants/{u}"
            if w.is_symlink():
                w.unlink()
        self.ecrire("etc/rtkc-station/station.toml", '[api]\nlisten = "0.0.0.0:8081"\n', 0o600)
        self.ecrire("var/lib/rtkc-station/etat", "restauré\n")

    def anciens_fichiers(self):
        return sorted((str(p.relative_to(self.r)), p.read_bytes() if p.is_file() and not p.is_symlink() else b"")
                      for p in self.r.rglob("*") if ANCIEN in str(p.relative_to(self.r)))

    def test_sans_reprise_ancienne_laissee_telle_quelle(self):
        """--sans-reprise (voie A) : installation neuve à côté, l'ancienne Station n'est ni reprise
        ni touchée (son retour arrière reste possible), et rien n'est refusé parce que les deux
        dossiers sont remplis."""
        if "--sans-reprise" not in self.texte:
            self.fail("option --sans-reprise absente de la copie")
        (self.r / "etc/systemd/system/rtkc-station.service").unlink()  # sans alias (Station d'avant le 18/12)
        self.voie_a()
        avant = self.anciens_fichiers()
        p, journal = self.lancer(sans_reprise=True)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertIn("laissée telle quelle", p.stdout)
        self.assertEqual(self.anciens_fichiers(), avant, "un fichier de l'ancienne Station a changé")
        self.assertEqual([j for j in journal if "usermod" in j or "groupmod" in j
                          or (f"{ANCIEN}-station" in j and " is-" not in j)], [], "ancienne Station touchée")
        self.assertFalse((self.r / "var/lib/rtkc-station-reprise").exists())
        self.assertEqual((self.r / "etc/rtkc-station/station.toml").read_text(), '[api]\nlisten = "0.0.0.0:8081"\n')
        unite = self.r / "etc/systemd/system/rtkc-station.service"
        self.assertTrue(unite.is_file() and not unite.is_symlink())
        self.assertTrue((self.r / "actifs/rtkc-station.service").exists())
        self.assertFalse((self.r / f"actifs/{ANCIEN}-station.service").exists())

    def test_sans_reprise_refus_si_ancienne_active(self):
        if "--sans-reprise" not in self.texte:
            self.fail("option --sans-reprise absente de la copie")
        (self.r / "etc/systemd/system/rtkc-station.service").unlink()
        avant, avant_systemd = self.anciens_fichiers(), self.systemd()
        p, journal = self.lancer(sans_reprise=True)
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("encore active ou activée", p.stderr)
        self.assertEqual(self.anciens_fichiers(), avant)
        self.assertEqual(self.systemd(), avant_systemd)
        self.assertEqual([j for j in journal if "disable" in j or "usermod" in j], [])

    def test_sans_reprise_refus_si_alias(self):
        """Nouvelle unité qui est un alias de l'ancienne : elle serait écrite au travers (défaut
        de la copie) ; refus sans changement."""
        if "--sans-reprise" not in self.texte:
            self.fail("option --sans-reprise absente de la copie")
        self.voie_a()
        avant, avant_systemd = self.anciens_fichiers(), self.systemd()
        p, journal = self.lancer(sans_reprise=True)
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("alias de l'ancienne Station", p.stderr)
        self.assertEqual(self.anciens_fichiers(), avant)
        self.assertEqual(self.systemd(), avant_systemd)

    def test_copie_garde_l_ancien_prefixe(self):
        self.assertRegex(self.texte, "(?m)^RTKC_ANCIEN_PREFIXE=" + ANCIEN + "$")
        for ligne in self.texte.splitlines():
            self.assertIsNone(re.match(r"poser_unite\s+\S+\s+[^<\s]", ligne), f"ancien nom écrit en entier : {ligne}")


class MiseAJour(unittest.TestCase):
    """mettre-a-jour.sh de la copie sur une Station d'avant le renommage : refus avant tout
    changement, avec la commande de reprise (install.sh)."""

    def test_refus_vers_install(self):
        t = copie("mettre-a-jour.sh")
        with tempfile.TemporaryDirectory() as d:
            r = pathlib.Path(d)
            s = r / "etc/systemd/system"
            s.mkdir(parents=True)
            (s / f"{ANCIEN}-station.service").write_text("[Service]\n")
            (s / "rtkc-station.service").symlink_to(f"{ANCIEN}-station.service")
            garde = morceau(t, "command -v systemctl", "systemctl cat ")
            unit = next(l for l in t.splitlines() if l.startswith("UNIT="))
            script = ("set -euo pipefail\nR=\"$1\"\ndie() { echo \"ÉCHEC : $*\" >&2; exit 1; }\n"
                      + racine(unit) + "\n" + racine(garde) + "\necho suite\n")
            p = subprocess.run(["bash", "-c", script, "essai", str(r)], capture_output=True, text=True, timeout=20)
            self.assertNotEqual(p.returncode, 0, p.stdout)
            self.assertNotIn("suite", p.stdout)
            self.assertIn("sudo bash install.sh --binary ./rtkc-station", p.stderr)


class Presence(unittest.TestCase):
    """Qui est « une Station d'avant le renommage » (ancienne_station_presente). Dans le dépôt,
    anciens et nouveaux noms sont les mêmes : jamais de reprise. Dans la copie publiée (marque
    appliquée ici, ou copie exportée elle-même), ils diffèrent : une installation neuve n'est pas
    prise pour une ancienne Station, et une ancienne Station est reconnue par son unité ou par ses
    dossiers. Défaut corrigé le 21/12/2026 : cet essai était sauté dans la copie exportée."""

    def presente(self, texte, preparer=None):
        with tempfile.TemporaryDirectory() as d:
            r = pathlib.Path(d)
            if preparer:
                preparer(r)
            entete = "\n".join(l for l in texte.splitlines()
                               if re.match(r"(ETC|VAR|UNIT|STATE_DIR|OS_STATUS|COMPTE|LIBEXEC)=", l))
            script = ("R=\"$1\"\n" + racine(entete) + "\n"
                      + racine(morceau(texte, "# --- 0. Reprise d'une Station", "# --- fin de la reprise"))
                      + "\nif ancienne_station_presente; then echo oui; else echo non; fi\n")
            p = subprocess.run(["bash", "-c", script, "essai", str(r)], capture_output=True, text=True, timeout=20)
            return p.stdout.strip() + p.stderr

    def test_rien_a_reprendre_dans_le_depot(self):
        if not MARQUE.exists():
            # Copie exportée : son install.sh est celui de la copie (essai suivant).
            self.assertTrue((ICI / "rtkc-station.service").exists(), "ni dépôt, ni copie renommée")
            return
        t = (ICI / "install.sh").read_text(encoding="utf-8")
        a = ANCIEN
        # Même avec tous les dossiers et l'unité du dépôt présents : ce sont les siens.
        self.assertEqual(self.presente(t, lambda r: [
            (r / f"etc/{a}-station").mkdir(parents=True), (r / f"var/lib/{a}-station").mkdir(parents=True),
            (r / "etc/systemd/system").mkdir(parents=True),
            (r / f"etc/systemd/system/{a}-station.service").write_text("[Service]\n")]), "non")

    def test_copie_installation_neuve(self):
        self.assertEqual(self.presente(copie()), "non")

    def test_copie_reconnait_l_ancienne(self):
        a, t = ANCIEN, copie()

        def unite(r):
            (r / "etc/systemd/system").mkdir(parents=True)
            (r / f"etc/systemd/system/{a}-station.service").write_text("[Service]\n")
        for nom, preparer in (("unité", unite),
                              ("configuration", lambda r: (r / f"etc/{a}-station").mkdir(parents=True)),
                              ("données", lambda r: (r / f"var/lib/{a}-station").mkdir(parents=True))):
            self.assertEqual(self.presente(t, preparer), "oui", nom)

        def lien(r):
            (r / "etc/systemd/system").mkdir(parents=True)
            (r / f"etc/systemd/system/{a}-station.service").symlink_to("rtkc-station.service")
        # Un simple alias de l'ancien nom vers la nouvelle unité n'est pas une ancienne Station.
        self.assertEqual(self.presente(t, lien), "non")


if __name__ == "__main__":
    unittest.main()

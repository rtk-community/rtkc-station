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
curl() { note "curl $*"; [ -e "$R/repond" ]; }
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
                  + "rm -f \"$R/usr/local/bin/$BIN\"; printf '#!/bin/sh\\n# programme rtkc\\nexit 0\\n' > \"$R/usr/local/bin/$BIN\"\n"
                  # Comme le vrai programme : exécutable, et --check accepte la configuration reprise.
                  + "chmod 0755 \"$R/usr/local/bin/$BIN\"\n"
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

    def test_controle_a_l_adresse_ecoutee(self):
        """La Station reprise est interrogée là où elle écoute, pas toujours sur 127.0.0.1."""
        for listen, hote in (("0.0.0.0:8081", "127.0.0.1:8081"), ("192.0.2.5:8081", "192.0.2.5:8081"),
                             ("[::]:8081", "[::1]:8081")):
            with self.subTest(listen):
                self.setUp()
                self.toml = self.toml.replace("0.0.0.0:8081", listen)
                self.ecrire(f"etc/{ANCIEN}-station/station.toml", self.toml, 0o600)
                p, journal = self.lancer()
                self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
                urls = [j.split()[-1] for j in journal if j.startswith("curl ")]
                self.assertEqual(urls, [f"http://{hote}/health"])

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


class PaquetACote(unittest.TestCase):
    """mettre-a-jour.sh du paquet (c_port/station-paquet) sur une Station installée à côté d'une
    ancienne installation : anciens dossiers ou ancien service encore présents, ancienne Station
    arrêtée et désactivée.

    Défaut : le script appelait install.sh sans --sans-reprise. install.sh voulait reprendre
    l'ancienne Station et refusait, à l'étape 6, après la sauvegarde, et le message proposait un
    retour arrière sans objet. Désormais : sans l'option, arrêt avant l'étape 1, rien n'est créé ;
    avec, install.sh la reçoit. L'option n'est jamais ajoutée d'office.

    Le vrai script est lancé en entier (--paquet-non-publie : la signature s'essaie dans
    test-signature-paquet.py), sur une fausse racine (MAJ_RACINE), avec de faux systemctl, sudo,
    runuser, curl et sleep, un faux programme, et un faux install.sh qui note ses options et
    refuse comme le vrai : il porte la fonction ancienne_station_presente du vrai install.sh."""

    SCRIPT = "c_port/station-paquet/mettre-a-jour.sh"
    # Commande passée à install.sh sans aucune option donnée au script.
    BASE = "--binary ./rtkc-station --edition station"
    # Fin de la dernière ligne d'une mise à jour réussie.
    FAITE = "Station de RTK Community 9.9.9"

    @classmethod
    def setUpClass(cls):
        cls.OPTIONS = cls.BASE + " --sans-pare-feu"
        cls.maj = ICI.parents[1] / cls.SCRIPT
        if not cls.maj.exists():
            raise unittest.SkipTest(f"{cls.SCRIPT} absent de cette copie")
        cls.install = copie()
        cls.presente = racine("\n".join(
            [l for l in cls.install.splitlines() if re.match(r"(ETC|RTKC_ANCIEN_PREFIXE|A_ETC|A_VAR|SYSTEMD_DIR|A_UNIT)=", l)]
            + [morceau(cls.install, "ancienne_station_presente() {", "\n}\n") + "\n}"]))

    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.d = pathlib.Path(d.name)
        self.r = self.d / "racine"
        self.k = self.d / "rtkc-station-c-essai"
        self.k.mkdir()
        programme = ("#!/bin/sh\ncase \" $* \" in *\" --version \"*) echo 'Station de RTK Community %s' ;; esac\n")
        self.ecrire(self.k / "rtkc-station", programme % "9.9.9", 0o755)
        self.ecrire(self.k / "station-launcher.sh", "#!/bin/sh\n# lanceur du paquet\n", 0o755)
        shutil.copy(self.maj, self.k / "mettre-a-jour.sh")
        self.ecrire(self.k / "install.sh",
                    "set -euo pipefail\nR=\"$MAJ_RACINE\"\nprintf '%s\\n' \"$*\" > \"$R/install-args\"\n"
                    + self.presente + "\n"
                    + "case \" $* \" in *\" --sans-reprise \"*) ;; *)\n"
                    + "  if ancienne_station_presente; then\n"
                    + "    echo 'ÉCHEC : reprise impossible : les deux dossiers existent ; rien n a changé' >&2; exit 1\n"
                    + "  fi ;;\nesac\n"
                    + "install -m 0755 \"$2\" \"$R/usr/local/bin/rtkc-station\"\n")
        # Station déjà passée au programme unique (marque), en service.
        self.ecrire(self.r / "usr/local/bin/rtkc-station", programme % "9.9.8", 0o755)
        self.ecrire(self.r / "usr/local/libexec/rtkc/station-launcher.sh", "#!/bin/sh\n", 0o755)
        self.ecrire(self.r / "usr/local/libexec/rtkc/programme-unique", "essai\n")
        self.ecrire(self.r / "etc/systemd/system/rtkc-station.service", "[Service]\n")
        self.ecrire(self.r / "etc/rtkc-station/station.toml", "[station]\nname = \"essai\"\n", 0o600)
        (self.r / "var/lib/rtkc-station").mkdir(parents=True)
        (self.r / "var/tmp").mkdir(parents=True)
        (self.d / "home").mkdir()
        (self.d / "tmp").mkdir()
        faux = self.d / "faux"
        self.ecrire(faux / "systemctl", "#!/bin/sh\necho \"$*\" >> \"$MAJ_RACINE/../systemctl.log\"\n"
                    "case \"$*\" in\n"
                    "  *ExecStart*) echo \"$MAJ_RACINE/usr/local/libexec/rtkc/station-launcher.sh $MAJ_RACINE/usr/local/bin/rtkc-station\" ;;\n"
                    "  *Environment*) echo \"STATION_CONFIG=$MAJ_RACINE/etc/rtkc-station/station.toml STATION_BASE_DIR=$MAJ_RACINE/var/lib/rtkc-station STATION_LISTEN=127.0.0.1:18099\" ;;\n"
                    # Ancienne Station : arrêtée et désactivée, sauf si l'essai pose le fichier témoin.
                    f"  is-active*{ANCIEN}-station*) [ -e \"$MAJ_RACINE/../ancienne-active\" ] || exit 3 ;;\n"
                    f"  is-enabled*{ANCIEN}-station*) [ -e \"$MAJ_RACINE/../ancienne-activee\" ] || exit 1 ;;\n"
                    "esac\nexit 0\n", 0o755)
        self.ecrire(faux / "sudo", "#!/bin/sh\nexec \"$@\"\n", 0o755)
        self.ecrire(faux / "runuser", "#!/bin/sh\n[ \"$1\" = -u ] && shift 2\n[ \"$1\" = -- ] && shift\nexec \"$@\"\n", 0o755)
        self.ecrire(faux / "curl", "#!/bin/sh\nexit 0\n", 0o755)
        self.ecrire(faux / "sleep", "#!/bin/sh\nexit 0\n", 0o755)
        self.env = {"PATH": f"{faux}:{os.environ['PATH']}", "HOME": str(self.d / "home"), "LC_ALL": "C.UTF-8",
                    "MAJ_RACINE": str(self.r), "TMPDIR": str(self.d / "tmp")}

    @staticmethod
    def ecrire(chemin, texte, mode=0o644):
        chemin.parent.mkdir(parents=True, exist_ok=True)
        chemin.write_text(texte, encoding="utf-8")
        chemin.chmod(mode)

    def ancienne(self, unite=True, etc=True, var=True):
        """Ancienne installation laissée à côté : service arrêté et désactivé (fichier seul)."""
        a = ANCIEN
        if unite:
            self.ecrire(self.r / f"etc/systemd/system/{a}-station.service", "[Service]\n")
        if etc:
            self.ecrire(self.r / f"etc/{a}-station/station.toml", "[api]\nlisten = \"0.0.0.0:8081\"\n", 0o600)
        if var:
            self.ecrire(self.r / f"var/lib/{a}-station/bin/previous.json", "{}\n")

    def etat(self):
        """Tout ce qui existe sous la fausse racine et le dossier personnel : type, droits, date, contenu."""
        vu = []
        for base in (self.r, self.d / "home", self.d / "tmp"):
            for p in sorted(base.rglob("*")):
                s = p.lstat()
                contenu = os.readlink(p) if p.is_symlink() else (p.read_bytes() if p.is_file() else b"")
                vu.append((str(p.relative_to(self.d)), s.st_mode, s.st_mtime_ns, contenu))
        return vu

    def lancer(self, *options):
        return subprocess.run(["bash", "mettre-a-jour.sh", "--paquet-non-publie", *options], cwd=self.k,
                              capture_output=True, text=True, timeout=60, env=self.env)

    def options_recues(self):
        f = self.r / "install-args"
        return f.read_text().strip() if f.exists() else None

    def sauvegardes(self):
        return sorted(p.name for p in (self.d / "home").glob("station-avant-maj-*"))

    def install_reprendrait(self):
        """Réponse du vrai ancienne_station_presente d'install.sh sur la fausse racine."""
        p = subprocess.run(["bash", "-c", "R=\"$1\"\n" + self.presente + "\nif ancienne_station_presente; then echo oui; else echo non; fi\n",
                            "essai", str(self.r)], capture_output=True, text=True, timeout=20)
        self.assertIn(p.stdout.strip(), ("oui", "non"), p.stderr)
        return p.stdout.strip() == "oui"

    def assert_arret_avant_tout(self, p, avant):
        self.assertEqual(p.returncode, 1, p.stdout + p.stderr)
        self.assertIn("ÉCHEC : une ancienne installation est encore présente à côté de cette Station", p.stderr)
        self.assertIn("--sans-reprise", p.stderr, "l'option est nommée")
        self.assertIn("rien n'a changé", p.stderr)
        # La condition se contrôle sans la documentation, qui n'est pas dans le paquet.
        self.assertIn(f"systemctl is-active {ANCIEN}-station", p.stderr)
        self.assertIn(f"systemctl is-enabled {ANCIEN}-station", p.stderr)
        self.assertIn("sans retirer les autres options", p.stderr)
        self.assertNotIn("== ", p.stdout, "aucune étape commencée (arrêt avant l'étape 1)")
        self.assertNotIn("retour arrière", p.stdout + p.stderr, "aucun retour arrière proposé")
        self.assertEqual(self.sauvegardes(), [], "aucune sauvegarde créée")
        self.assertIsNone(self.options_recues(), "install.sh jamais appelé")
        self.assertEqual(self.etat(), avant, "rien de créé, rien de changé")
        appels = (self.d / "systemctl.log").read_text().splitlines()
        self.assertEqual(appels, ["cat rtkc-station"], "une seule lecture de systemd, aucune action")

    def test_sans_l_option_arret_avant_l_etape_1(self):
        self.ancienne()
        self.assertTrue(self.install_reprendrait())
        avant = self.etat()
        p = self.lancer("--sans-pare-feu")
        self.assert_arret_avant_tout(p, avant)
        for reste in (f"etc/systemd/system/{ANCIEN}-station.service", f"etc/{ANCIEN}-station", f"var/lib/{ANCIEN}-station"):
            self.assertIn(str(self.r / reste), p.stderr, "ce qui a été trouvé est nommé")

    def test_avec_l_option_install_la_recoit(self):
        self.ancienne()
        anciens = [e for e in self.etat() if ANCIEN in e[0]]
        # Donnée avant --sans-pare-feu : install.sh la reçoit quand même en dernier.
        p = self.lancer("--sans-reprise", "--sans-pare-feu")
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertEqual(self.options_recues(), self.OPTIONS + " --sans-reprise")
        self.assertIn("Mise à jour faite : " + self.FAITE, p.stdout)
        self.assertEqual(len(self.sauvegardes()), 1, "sauvegarde créée, comme pour toute mise à jour")
        self.assertEqual([e for e in self.etat() if ANCIEN in e[0] and "station-avant-maj" not in e[0]], anciens,
                         "ancienne installation intacte")

    def test_option_jamais_ajoutee_d_office(self):
        """Sans ancienne installation : rien ne change à la commande passée à install.sh ; avec
        l'option donnée pour rien, elle est transmise telle quelle. Ce qu'install.sh en fait est son
        affaire : il ne retire alors pas une unité annexe restée à l'ancien nom (poser_unite)."""
        self.assertFalse(self.install_reprendrait())
        p = self.lancer("--sans-pare-feu")
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertEqual(self.options_recues(), self.OPTIONS)
        p = self.lancer()
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertEqual(self.options_recues(), self.BASE)
        p = self.lancer("--sans-reprise")
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertEqual(self.options_recues(), self.BASE + " --sans-reprise")

    def test_meme_detection_qu_install(self):
        """Chaque forme de reste : le script s'arrête avant l'étape 1 exactement quand le vrai
        install.sh voudrait reprendre (ancienne_station_presente), liens compris ; sinon il va
        au bout sans l'option."""
        a = ANCIEN
        s, etc, var = f"etc/systemd/system/{a}-station.service", f"etc/{a}-station", f"var/lib/{a}-station"

        def dossier(rel):
            return lambda: (self.r / rel).mkdir(parents=True)

        def fichier(rel):
            return lambda: self.ecrire(self.r / rel, "[Service]\n")

        def lien(rel, cible):
            def poser():
                (self.d / "ailleurs").mkdir(exist_ok=True)
                self.ecrire(self.d / "ailleurs/fichier", "x\n")
                (self.r / rel).symlink_to({"dossier": self.d / "ailleurs", "fichier": self.d / "ailleurs/fichier",
                                           "rien": self.d / "absent", "service": "rtkc-station.service"}[cible])
            return poser

        cas = [("service seul (fichier)", fichier(s), True),
               ("dossier de configuration seul", dossier(etc), True),
               ("dossier de données seul", dossier(var), True),
               ("configuration : lien vers un dossier", lien(etc, "dossier"), True),
               ("données : lien vers un dossier", lien(var, "dossier"), True),
               ("service : lien vers le nouveau service", lien(s, "service"), False),
               ("service : lien vers un fichier", lien(s, "fichier"), False),
               ("configuration : lien vers un fichier", lien(etc, "fichier"), False),
               ("configuration : lien mort", lien(etc, "rien"), False),
               ("configuration : fichier ordinaire", fichier(etc), False),
               ("service : dossier", dossier(s), False)]
        for nom, poser, attendu in cas:
            with self.subTest(cas=nom):
                self.setUp()
                poser()
                self.assertEqual(self.install_reprendrait(), attendu, "le vrai install.sh")
                avant = self.etat()
                p = self.lancer("--sans-pare-feu")
                if attendu:
                    self.assert_arret_avant_tout(p, avant)
                else:
                    self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
                    self.assertEqual(self.options_recues(), self.OPTIONS)

    def test_meme_fonction_qu_install(self):
        """La fonction de détection du script est celle d'install.sh, ligne pour ligne."""
        ici = morceau(self.maj.read_text(encoding="utf-8"), "ancienne_station_presente() {", "\n}\n")
        la = morceau((ICI / "install.sh").read_text(encoding="utf-8"), "ancienne_station_presente() {", "\n}\n")
        self.assertTrue(la, "fonction introuvable dans install.sh")
        self.assertEqual(ici, la)

    def test_controle_seul_avec_restes(self):
        """Ancien paquet en service (pas de marque), script lancé sans --vers-programme-unique :
        le contrôle seul. Avec des restes et sans l'option, même arrêt avant l'étape 1 (code 1) :
        l'aperçu annoncerait une mise à jour qu'install.sh refuserait. Avec l'option, le contrôle
        seul se fait comme avant (code 2), rien n'est créé, install.sh n'est pas appelé."""
        (self.r / "usr/local/libexec/rtkc/programme-unique").unlink()
        self.ancienne()
        avant = self.etat()
        self.assert_arret_avant_tout(self.lancer("--sans-pare-feu"), avant)
        p = self.lancer("--sans-pare-feu", "--sans-reprise")
        self.assertEqual(p.returncode, 2, p.stdout + p.stderr)
        self.assertIn("Ce que ferait la mise à jour (rien n'a été changé)", p.stdout)
        self.assertIn("sans l'option --vers-programme-unique", p.stderr)
        self.assertEqual(self.sauvegardes(), [])
        self.assertIsNone(self.options_recues(), "install.sh jamais appelé")
        # Le dossier de contrôle (var/tmp) est créé puis retiré : noms, droits et contenus, sans les dates.
        self.assertEqual([(e[0], e[1], e[3]) for e in self.etat()], [(e[0], e[1], e[3]) for e in avant],
                         "rien de créé ni de changé à la fin du contrôle seul")
        # Sans restes, le contrôle seul ne change pas : code 2, avec ou sans l'option.
        self.setUp()
        (self.r / "usr/local/libexec/rtkc/programme-unique").unlink()
        self.assertEqual(self.lancer("--sans-pare-feu").returncode, 2)

    def test_station_neuve_sans_marque(self):
        """Station installée neuve par le install.sh d'un paquet publié : il ne pose pas la marque,
        mais le programme en service est déjà le programme unique. La mise à jour se fait sans
        --vers-programme-unique. Défaut : refus, code 2, avec la commande des notes de version."""
        def en_service(texte):
            self.setUp()
            (self.r / "usr/local/libexec/rtkc/programme-unique").unlink()
            self.ecrire(self.r / "usr/local/bin/rtkc-station", f"#!/bin/sh\necho '{texte}'\n", 0o755)
            return self.lancer("--sans-pare-feu")

        for version in ("1.0.0-rc.1", "1.0.0-rc.2", "1.0.0", "1.2.3"):
            with self.subTest(version=version):
                p = en_service("RTKC Station " + version)
                self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
                self.assertIn(f"paquet en service : programme unique (RTKC Station {version})", p.stdout)
                self.assertEqual(self.options_recues(), self.OPTIONS)
                self.assertTrue((self.r / "usr/local/libexec/rtkc/programme-unique").is_file(), "marque posée")
        # Ancien paquet en Rust (0.1.0), autre programme, numéro illisible : l'option reste exigée.
        for texte in ("RTKC Station 0.1.0", "RTKC Station Master 1.0.0", "RTKC Station dev", "RTKC Station", ""):
            with self.subTest(texte=texte):
                p = en_service(texte)
                self.assertEqual(p.returncode, 2, p.stdout + p.stderr)
                self.assertIn("sans l'option --vers-programme-unique", p.stderr)
                self.assertIsNone(self.options_recues(), "install.sh jamais appelé")

    def test_refus_apres_provenance_master(self):
        """Ancienne Station Master à son premier passage, avec l'option, install.sh refuse (ancienne
        Station encore active) : l'étape 5 a déjà écrit la provenance « master ». Ici le retour
        arrière proposé sert à quelque chose : il la retire (docs/publication.md le dit)."""
        (self.r / "usr/local/libexec/rtkc/programme-unique").unlink()
        maitre = self.r / "usr/local/bin/rtkc-station-master"
        (self.r / "usr/local/bin/rtkc-station").rename(maitre)
        f = self.d / "faux/systemctl"
        f.write_text(f.read_text().replace("$MAJ_RACINE/usr/local/bin/rtkc-station\"", "$MAJ_RACINE/usr/local/bin/rtkc-station-master\""))
        self.ancienne()
        self.ecrire(self.k / "install.sh", "printf '%s\\n' \"$*\" > \"$MAJ_RACINE/install-args\"\n"
                    "echo \"ÉCHEC : --sans-reprise : l'ancienne Station est encore active ou activée ; rien n'a changé\" >&2\nexit 1\n")
        prov = self.r / "var/lib/rtkc-station/mode-transition/legacy-edition"
        self.assertFalse(prov.exists())
        p = self.lancer("--sans-pare-feu", "--sans-reprise", "--vers-programme-unique")
        self.assertEqual(p.returncode, 1, p.stdout + p.stderr)
        self.assertEqual(self.options_recues(), self.OPTIONS + " --sans-reprise")
        self.assertIn("installation en échec ; retour arrière : sudo bash", p.stderr)
        self.assertEqual(prov.read_text(), "master\n", "provenance écrite avant le refus")
        self.assertEqual(len(self.sauvegardes()), 1)
        self.assertTrue(maitre.is_file() and not maitre.is_symlink(), "programme en service inchangé")

    def test_refus_d_install_garde(self):
        """Avec l'option, les refus restent ceux d'install.sh (ancienne Station active ou activée,
        service en lien vers l'ancienne : test_sans_reprise_refus_* ci-dessus) : le script ne
        décide pas à sa place et lui passe la main."""
        self.ancienne()
        self.ecrire(self.k / "install.sh", "printf '%s\\n' \"$*\" > \"$MAJ_RACINE/install-args\"\n"
                    "echo \"ÉCHEC : --sans-reprise : l'ancienne Station est encore active ou activée ; rien n'a changé\" >&2\nexit 1\n")
        p = self.lancer("--sans-pare-feu", "--sans-reprise")
        self.assertEqual(p.returncode, 1, p.stdout + p.stderr)
        self.assertEqual(self.options_recues(), self.OPTIONS + " --sans-reprise")
        self.assertIn("encore active ou activée", p.stderr)

    def test_aide_et_option_inconnue(self):
        p = self.lancer("--sans-reprises")
        self.assertEqual(p.returncode, 1)
        self.assertIn("option inconnue : --sans-reprises", p.stderr)
        self.assertIn("--sans-pare-feu, --sans-reprise, --paquet-non-publie", p.stderr)
        self.assertIsNone(self.options_recues())
        entete = self.maj.read_text(encoding="utf-8").split("\nset -euo pipefail\n")[0]
        self.assertRegex(entete, r"(?m)^#   --sans-reprise ")


class PaquetRustACote(PaquetACote):
    """Les mêmes essais pour l'autre script de mise à jour, deploy/station/mettre-a-jour.sh : il
    appelle install.sh de la même façon (étape 5), sans --edition.

    Défaut : il ne connaissait pas --sans-reprise. Avec l'ancien service encore présent, il
    s'arrêtait en renvoyant vers install.sh, qui refuse (la Station actuelle existe déjà) : aucune
    mise à jour possible. Avec les anciens dossiers seuls, install.sh refusait à l'étape 5, après
    la sauvegarde, avec un retour arrière sans objet. Désormais : même arrêt avant l'étape 1 et
    même option que le script du paquet.

    Comme l'autre, ce script place sous la fausse racine (MAJ_RACINE) tous les chemins du système
    qu'il lit ou écrit lui-même : rien n'est lu ni créé dans les vrais /var/tmp, /usr/local et
    /etc de la machine qui lance l'essai (test_rien_hors_de_la_fausse_racine).

    Trois essais hérités ne valent pas pour ce script et sont retirés de cette classe : ils portent
    sur le passage au programme unique (--vers-programme-unique), option qu'il n'a pas. Ils
    tournent toujours, dans PaquetACote, pour le script qui la porte."""

    SCRIPT = "deploy/station/mettre-a-jour.sh"
    BASE = "--binary ./rtkc-station"
    test_controle_seul_avec_restes = None
    test_station_neuve_sans_marque = None
    test_refus_apres_provenance_master = None

    def test_rien_hors_de_la_fausse_racine(self):
        """Mise à jour menée jusqu'au bout : le dossier de contrôle est créé puis retiré sous la
        fausse racine, et le programme, le lanceur et le service gardés dans la sauvegarde sont
        ceux de la fausse racine, pas ceux de la machine."""
        texte = self.maj.read_text(encoding="utf-8").split("\n  cat <<'RETOUR'\n")
        self.assertEqual(len(texte), 2, "début de retour-arriere.sh introuvable")
        avant, reste = texte[0], texte[1].split("\nRETOUR\n", 1)[1]
        for ligne in (avant + reste).splitlines():
            if ligne.lstrip().startswith("#"):
                continue
            self.assertNotRegex(ligne, r"(?<![\w}.$!])/(usr|var|etc)/", "chemin du système sans la fausse racine")
        self.ancienne()
        self.ecrire(self.r / "etc/systemd/system/rtkc-station.service", "[Service]\n# service de la fausse racine\n")
        controles = self.d / "controles"
        f = self.d / "faux/runuser"
        f.write_text(f.read_text().replace("exec \"$@\"", f"dirname \"$1\" >> \"{controles}\"\nexec \"$@\""))
        p = self.lancer("--sans-reprise")
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        # runuser lance le programme copié dans le dossier de contrôle, puis cat (sans dossier).
        lieux = set(controles.read_text().splitlines()) - {"."}
        self.assertEqual(len(lieux), 1, lieux)
        lieu = pathlib.Path(lieux.pop())
        self.assertEqual(lieu.parent, self.r / "var/tmp", "dossier de contrôle sous la fausse racine")
        self.assertFalse(lieu.exists(), "dossier de contrôle retiré à la sortie")
        self.assertEqual(list((self.r / "var/tmp").iterdir()), [])
        (save,) = (self.d / "home").glob("station-avant-maj-*")
        self.assertIn("9.9.8", (save / "rtkc-station").read_text(), "programme gardé : celui de la fausse racine")
        self.assertEqual((save / "station-launcher.sh").read_text(), "#!/bin/sh\n")
        self.assertIn("service de la fausse racine", (save / "rtkc-station.service").read_text())

    def test_avec_l_option_refus_avant_l_etape_1(self):
        """Avec --sans-reprise, les deux refus d'install.sh (ancienne Station encore active ou
        activée, service de cette Station en lien vers l'ancienne) arrêtent le script avant
        l'étape 1 : aucune sauvegarde, aucun retour arrière proposé, install.sh jamais appelé.
        Avant : refus à l'étape 5, après la copie de sauvegarde, avec un retour arrière sans objet."""
        def active():
            (self.d / "ancienne-active").write_text("")

        def activee():
            (self.d / "ancienne-activee").write_text("")

        def alias():
            (self.r / "etc/systemd/system/rtkc-station-secours.service").symlink_to(f"{ANCIEN}-station.service")

        for nom, poser, attendu in (("active", active, "encore active ou activée"),
                                    ("activée", activee, "encore active ou activée"),
                                    ("alias", alias, "est un alias de l'ancienne Station")):
            for restes in ({}, {"unite": False}):
                with self.subTest(cas=nom, restes=restes):
                    self.setUp()
                    self.ancienne(**restes)
                    poser()
                    avant = self.etat()
                    p = self.lancer("--sans-pare-feu", "--sans-reprise")
                    self.assertEqual(p.returncode, 1, p.stdout + p.stderr)
                    self.assertIn("ÉCHEC : --sans-reprise : ", p.stderr)
                    self.assertIn(attendu, p.stderr)
                    self.assertIn("rien n'a changé", p.stderr)
                    self.assertNotIn("== ", p.stdout, "aucune étape commencée")
                    self.assertNotIn("retour arrière", p.stdout + p.stderr, "aucun retour arrière proposé")
                    self.assertNotIn("installation en échec", p.stderr)
                    self.assertEqual(self.sauvegardes(), [], "aucune sauvegarde créée")
                    self.assertIsNone(self.options_recues(), "install.sh jamais appelé")
                    self.assertEqual(self.etat(), avant, "rien de créé, rien de changé")
                    for appel in (self.d / "systemctl.log").read_text().splitlines():
                        self.assertRegex(appel, r"^(cat|is-active --quiet|is-enabled --quiet) ", "lecture seule de systemd")

    def test_avec_l_option_ancienne_arretee_systemd_interroge(self):
        """Ancienne Station arrêtée et désactivée : les deux questions sont posées à systemd avant
        l'étape 1, puis la mise à jour se fait."""
        self.ancienne()
        p = self.lancer("--sans-reprise")
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        appels = (self.d / "systemctl.log").read_text().splitlines()
        self.assertEqual(appels[:3], ["cat rtkc-station", f"is-active --quiet {ANCIEN}-station.service",
                                      f"is-enabled --quiet {ANCIEN}-station.service"])

    def test_arret_avant_l_etape_4(self):
        """L'arrêt vient avant la sauvegarde et avant l'appel à install.sh, même quand seuls les
        anciens dossiers restent (avant : échec à l'étape 5, sauvegarde déjà créée)."""
        self.ancienne(unite=False)
        avant = self.etat()
        p = self.lancer()
        self.assert_arret_avant_tout(p, avant)
        self.assertNotIn("installation en échec", p.stderr)

    def test_message_de_cote_pas_celui_de_la_reprise(self):
        """Ancien service et service actuel tous deux en fichier ordinaire : c'est une Station
        installée à côté. Le message nomme --sans-reprise et ne renvoie plus vers install.sh seul,
        qui refuserait."""
        self.ancienne(etc=False, var=False)
        avant = self.etat()
        p = self.lancer("--sans-pare-feu")
        self.assert_arret_avant_tout(p, avant)
        self.assertNotIn("elle se reprend avec install.sh", p.stderr)

    def test_ancienne_seule_toujours_vers_install(self):
        """Ancienne Station jamais reprise (service actuel absent, ou simple lien vers l'ancien) :
        le renvoi vers install.sh reste, avec ou sans --sans-reprise. Rien n'est créé.

        Ce comportement n'a pas changé : l'essai le garde pour la suite, il ne prouve pas un défaut
        d'avant. Il échoue pourtant avec le script d'avant la correction, pour une seule raison :
        ce script cherchait l'ancien service dans le vrai /etc, pas sous la fausse racine."""
        for nom in ("lien vers l'ancien", "absent"):
            for options in ((), ("--sans-reprise",)):
                with self.subTest(service_actuel=nom, options=options):
                    self.setUp()
                    self.ancienne()
                    actuel = self.r / "etc/systemd/system/rtkc-station.service"
                    actuel.unlink()
                    if nom != "absent":
                        actuel.symlink_to(f"{ANCIEN}-station.service")
                    avant = self.etat()
                    p = self.lancer(*options)
                    self.assertEqual(p.returncode, 1, p.stdout + p.stderr)
                    self.assertIn(f"ÉCHEC : Station d'avant le renommage ({ANCIEN}-station.service)", p.stderr)
                    self.assertIn("sudo bash install.sh --binary ./rtkc-station", p.stderr)
                    self.assertNotIn("== ", p.stdout)
                    self.assertEqual(self.sauvegardes(), [])
                    self.assertIsNone(self.options_recues(), "install.sh jamais appelé")
                    self.assertEqual(self.etat(), avant, "rien de créé, rien de changé")
                    self.assertFalse((self.d / "systemctl.log").exists(), "systemd jamais interrogé")


if __name__ == "__main__":
    unittest.main()

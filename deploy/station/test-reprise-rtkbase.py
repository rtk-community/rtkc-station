#!/usr/bin/env python3
"""install.sh --replace-rtkbase : relancé, interrompu ou suivi d'un retour, il ne vide jamais la
configuration de la Station ni le relevé des services RTKBase.

Défauts corrigés : relancer la même commande après une reprise réussie écrivait une configuration
sans caster et vidait le relevé (plus de retour à RTKBase) ; --listen était ignoré avec
--replace-rtkbase (retour à RTKBase à tort, ou page ouverte sur toutes les interfaces).

L'essai lance install.sh EN ENTIER, ses chemins système déplacés sous une fausse racine, avec le
vrai programme pour la reprise de settings.conf et de faux systemctl, runuser, curl, stat… Ni root,
ni systemd, ni récepteur, ni contact extérieur.
Usage : python3 deploy/station/test-reprise-rtkbase.py <rtkc-station> [install.sh]"""
import os
import pathlib
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import tomllib
import unittest
import urllib.error
import urllib.request

ICI = pathlib.Path(__file__).resolve().parent
PROGRAMME = pathlib.Path(sys.argv.pop(1)).resolve() if len(sys.argv) > 1 else None
INSTALL = pathlib.Path(sys.argv.pop(1)).resolve() if len(sys.argv) > 1 else ICI / "install.sh"
# Ancien préfixe, écrit en deux morceaux : la marque de la copie ne le renomme pas ici.
ANCIEN = "milli" + "pede"

SETTINGS = """[main]
position='48.0 2.0 100.0'
com_port='ttyACM0'
com_port_settings='115200:8:n:1'
receiver='u-blox_ZED-F9P'
receiver_format='ubx'
antenna_info='ADVNULLANTENNA'
[ntrip_A]
svr_addr_a='127.0.0.1'
svr_port_a='9'
svr_pwd_a='x'
mnt_name_a='ESSAIA'
rtcm_msg_a='1004,1005,1077'
[ntrip_B]
svr_addr_b='127.0.0.1'
svr_port_b='9'
svr_pwd_b='x'
mnt_name_b='ESSAIB'
rtcm_msg_b='1004,1005,1077'
"""
SERVICES = ["str2str_tcp", "str2str_ntrip_A", "str2str_ntrip_B", "rtkbase_web"]

# Faux outils, dans un dossier placé en tête du PATH. @R@ : fausse racine.
OUTILS = {
    "systemctl": r"""#!/bin/bash
S=@R@/sd; c=$1; shift; now=0; l=()
for a in "$@"; do case "$a" in --now) now=1 ;; -*) ;; *) l+=("${a%.service}") ;; esac; done
case "$c" in is-*) ;; *) echo "$c ${l[*]}" >> @R@/appels ;; esac
for u in "${l[@]}"; do case "$c" in
  is-enabled) [ -e "$S/$u.enabled" ] || exit 1 ;;
  is-active) [ -e "$S/$u.active" ] || exit 3 ;;
  enable) # Ctrl-C (tout le groupe) pendant le retour à RTKBase.
          [ ! -e @R@/ctrl_c ] || [ "$u" != str2str_tcp ] || kill -INT 0
          [ "$(cat @R@/panne 2>/dev/null)" != "$u" ] || exit 1
          : > "$S/$u.enabled"; [ $now = 0 ] || : > "$S/$u.active" ;;
  stop) rm -f "${S:?}/${u:?}.active" ;;
  start|restart) : > "$S/$u.active"
           # Session SSH fermée pendant que la Station démarre.
           [ ! -e @R@/session_fermee ] || kill -HUP $PPID
           [ ! -e @R@/ctrl_c ] || kill -INT 0 ;;
  disable) # Sortie du script plus lue : « | tee » arrêté, session sans terminal coupée.
           if [ -e @R@/lecteur ]; then
             l=$(cat @R@/lecteur); kill "$l" 2>/dev/null; while [ -e "/proc/$l/fd/0" ]; do :; done
           fi
           rm -f "${S:?}/${u:?}.enabled"; [ $now = 0 ] || rm -f "${S:?}/${u:?}.active"
           # Coupure de courant : le script meurt sans rien pouvoir faire.
           [ "$(cat @R@/coupure 2>/dev/null)" != "$u" ] || kill -KILL $PPID ;;
esac; done
exit 0
""",
    "runuser": '#!/bin/bash\n[ "$1" = -u ] && [ "$3" = -- ] || exit 99\nshift 3\nexec "$@"\n',
    "id": '#!/bin/bash\n[ "${1:-}" != -u ] || echo 0\nexit 0\n',
    "stat": '#!/bin/bash\ncase " $* " in *" %u "*) echo 0 ;; *) exec /usr/bin/stat "$@" ;; esac\n',
    "install": r"""#!/bin/bash
a=(); while [ $# -gt 0 ]; do case "$1" in -o|-g) shift 2 ;; *) a+=("$1"); shift ;; esac; done
exec /usr/bin/install "${a[@]}"
""",
    # La Station répond sur ce que dit sa configuration : [api] listen, sinon 0.0.0.0:8080.
    "curl": r"""#!/bin/bash
url="${@: -1}"
[ -e @R@/recoit ] && [ -e @R@/sd/rtkc-station.active ] || exit 7
l=$(awk '/^\[/ { a = ($0 == "[api]") } a && /^listen/ { gsub(/.*= *"|".*/, ""); print; exit }' \
  @R@/etc/rtkc-station/station.toml)
l=${l:-0.0.0.0:8080}; h=${l%:*}
echo "$url" >> @R@/curl
case "$h" in 0.0.0.0) h=127.0.0.1 ;; "[::]") h="[::1]" ;; esac
[ "$url" = "http://$h:${l##*:}/api/status" ] && echo '{"state":"receiving"}'
""",
    "timedatectl": "#!/bin/sh\necho yes\n",
    "usermod": "#!/bin/sh\nexit 0\n",
    "useradd": "#!/bin/sh\nexit 0\n",
    "sleep": "#!/bin/sh\nexit 0\n",
    "journalctl": "#!/bin/sh\nexit 0\n",
}


class RepriseRtkbase(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.r = pathlib.Path(d.name).resolve() / "racine"
        for s in ("etc/systemd/system", "var/lib", "usr/local/bin", "usr/local/libexec", "opt/rtkbase",
                  "run/systemd/system", "sd", "outils", "paquet", "tmp"):
            (self.r / s).mkdir(parents=True)
        (self.r / "opt/rtkbase/settings.conf").write_text(SETTINGS)
        self.rtkbase(SERVICES)
        for nom, texte in OUTILS.items():
            f = self.r / "outils" / nom
            f.write_text(texte.replace("@R@", str(self.r)))
            f.chmod(0o755)
        for f in ("station-launcher.sh", "rtkc-station.service"):
            shutil.copy2(ICI / f, self.r / "paquet" / f)
        texte = re.sub(r"(?<![\w$}./-])/(etc|var/lib|usr/local|opt|home|root|run/systemd)(?=[/\s;\"]|$)",
                       lambda m: f"{self.r}/{m[1]}", INSTALL.read_text(encoding="utf-8"), flags=re.M)
        # Les parents de la fausse racine ne sont pas à root : ce contrôle-là n'est pas l'objet ici.
        texte, n = re.subn(r"^trusted_parent\(\) \{$.*?^\}$", "trusted_parent() { :; }", texte, flags=re.M | re.S)
        self.assertEqual(n, 1)
        (self.r / "paquet/install.sh").write_text(texte, encoding="utf-8")
        self.recoit(True)

    def recoit(self, oui):
        f = self.r / "recoit"
        f.write_text("") if oui else f.unlink(missing_ok=True)

    def rtkbase(self, services):
        for f in (self.r / "sd").iterdir():
            if not f.name.startswith("rtkc-"):
                f.unlink()
        for u in services:
            for e in ("enabled", "active"):
                (self.r / f"sd/{u}.{e}").write_text("")

    def en_service(self):
        noms = {f.name.rsplit(".", 1)[0] for f in (self.r / "sd").iterdir() if f.name.endswith(".active")}
        return sorted(n for n in noms if not n.startswith("rtkc-")), "rtkc-station" in noms

    def lancer(self, *options, **sortie):
        env = {"PATH": f"{self.r}/outils:{os.environ['PATH']}", "TMPDIR": str(self.r / "tmp"),
               "STATION_INSTALL_TTY": "/dev/null", "LC_ALL": "C.UTF-8"}
        # Groupe à part (kill -INT 0) et signaux par défaut, même si l'essai est lancé en arrière-plan.
        return subprocess.run(["bash", str(self.r / "paquet/install.sh"), "--binary", str(PROGRAMME), "--yes",
                               "--sans-pare-feu", *options], env=env, text=True, timeout=120,
                              start_new_session=True, preexec_fn=self.signaux_par_defaut,
                              **(sortie or {"capture_output": True}))

    @staticmethod
    def signaux_par_defaut():
        for s in (signal.SIGINT, signal.SIGHUP, signal.SIGTERM):
            signal.signal(s, signal.SIG_DFL)

    def reprendre(self, *options, **sortie):
        return self.lancer("--replace-rtkbase", *options, **sortie)

    def reussi(self, p):
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)

    @property
    def toml(self):
        return self.r / "etc/rtkc-station/station.toml"

    @property
    def releve(self):
        return self.r / "var/lib/rtkc-station-rtkbase/services.before"

    def casters(self):
        c = tomllib.loads(self.toml.read_text())
        return sorted(o["mountpoint"] for p in c["pipeline"] for o in p.get("output", []) if o["kind"] == "ntrip")

    def photo(self):
        """Tout ce qui est sous la fausse racine : fichiers, droits et contenus."""
        return {str(f.relative_to(self.r)): (f.lstat().st_mode, f.read_bytes() if f.is_file() else b"")
                for f in self.r.rglob("*")}

    def refuse(self, *options, dit):
        avant = self.photo()
        p = self.reprendre(*options)
        self.assertNotEqual(p.returncode, 0, "la reprise aurait dû être refusée :\n" + p.stdout + p.stderr)
        self.assertIn("rien n'a changé", p.stderr)
        self.assertIn(dit, p.stderr)
        self.assertEqual(self.photo(), avant, "un refus ne doit rien toucher")

    def pare_feu_station(self):
        unite = self.r / "etc/systemd/system"
        programme = self.r / "usr/local/sbin/rtkc-pare-feu"
        programme.parent.mkdir(exist_ok=True)
        programme.write_text("#!/bin/sh\n[ \"$1\" = couper ] || exit 1\necho couper >> " + str(self.r / "appels") + "\n")
        programme.chmod(0o755)
        nft = self.r / "outils/nft"
        nft.write_text("#!/bin/sh\nexit 0\n")
        nft.chmod(0o755)
        regles = self.r / "etc/rtkc/pare-feu.nft"
        regles.parent.mkdir(exist_ok=True)
        regles.write_text("test")
        prefixe = "rtkc-pare-feu"
        for fin in (".service", "-config.path", "-surveiller.timer", "-config.service", "-surveiller.service"):
            fichier = unite / (prefixe + fin)
            fichier.write_text(f"PathChanged={self.toml}\n" if fin == "-config.path" else
                               f"ExecStart={programme} --station {self.toml} surveiller\n")
            for etat in ("active", "enabled"):
                (self.r / "sd" / (fichier.name.removesuffix(".service") + "." + etat)).touch()
        return programme, regles

    def test_retour_puis_installation_simple_refusee(self):
        self.reussi(self.reprendre())
        self.reussi(self.lancer("--rollback"))
        avant = self.photo()
        p = self.lancer()
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("--replace-rtkbase", p.stderr)
        self.assertEqual(self.photo(), avant)

    def test_mise_a_jour_avec_un_seul_service_rallume(self):
        """RTKBase reste remplacé quand un seul de ses services est rallumé : la mise à jour passe.

        La refuser enverrait vers --replace-rtkbase, qui refuse aussi : plus aucune issue."""
        self.reussi(self.reprendre())
        self.assertGreater(len(SERVICES), 1)
        for e in ("enabled", "active"):
            (self.r / f"sd/{SERVICES[-1]}.{e}").write_text("")
        casters = self.casters()
        self.assertNotEqual(self.reprendre().returncode, 0)
        self.reussi(self.lancer())
        self.assertTrue(self.en_service()[1])
        self.assertEqual(self.casters(), casters)

    def test_rtkbase_entier_rallume_a_la_main(self):
        """Tout RTKBase rallumé sans --rollback : refus, et la commande conseillée fonctionne."""
        self.reussi(self.reprendre())
        self.rtkbase(SERVICES)
        avant = self.photo()
        p = self.lancer()
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("--replace-rtkbase", p.stderr)
        self.assertEqual(self.photo(), avant)
        self.reussi(self.reprendre())

    def test_desinstallation_sans_outil_du_pare_feu(self):
        """Outil déjà effacé et aucune règle chargée : la désinstallation va à son terme."""
        self.reussi(self.reprendre())
        outil, _ = self.pare_feu_station()
        outil.unlink()
        self.reussi(self.lancer("--uninstall"))
        self.assertFalse(list((self.r / "etc/systemd/system").glob("rtkc-pare-feu*")))

    def test_retour_coupe_la_protection_station(self):
        self.reussi(self.reprendre())
        outil, regles = self.pare_feu_station()
        self.reussi(self.lancer("--rollback"))
        self.assertIn("couper", (self.r / "appels").read_text().splitlines())
        self.assertFalse(list((self.r / "sd").glob("rtkc-pare-feu*.active")))
        self.assertTrue(outil.exists() and regles.exists())
        self.assertEqual(self.en_service(), (sorted(SERVICES), False))

    def test_desinstallation_retrait_station(self):
        self.reussi(self.reprendre())
        outil, regles = self.pare_feu_station()
        p = self.lancer("--uninstall", "--purge")
        self.reussi(p)
        self.assertIn("couper", (self.r / "appels").read_text().splitlines())
        self.assertFalse(list((self.r / "sd").glob("rtkc-pare-feu*.active")))
        self.assertFalse(list((self.r / "etc/systemd/system").glob("rtkc-pare-feu*")))
        self.assertFalse(outil.exists())
        self.assertFalse(regles.exists())
        self.assertTrue(self.releve.exists())
        for reste in ("rtkc-station-reprise", "rtkc-station-rtkbase", "compte rtkc"):
            self.assertIn(reste, p.stdout + p.stderr)

    def test_desinstallation_garde_la_protection_partagee(self):
        self.reussi(self.reprendre())
        outil, regles = self.pare_feu_station()
        (self.r / "opt/rtkc-hub").mkdir()
        p = self.lancer("--uninstall")
        self.reussi(p)
        self.assertTrue(outil.exists() and regles.exists())
        self.assertTrue((self.r / "sd/rtkc-pare-feu.active").exists())
        self.assertNotIn("couper", (self.r / "appels").read_text().splitlines())
        self.assertIn("Hub", p.stdout + p.stderr)

    def test_reglages_septentrio(self):
        source = self.r / "opt/rtkbase/settings.conf"
        source.write_text(SETTINGS.replace("u-blox_ZED-F9P", "Septentrio_Mosaic-X5")
                          .replace("receiver_format='ubx'", "receiver_format='sbf'"))
        cfg = source.parent / "receiver_cfg"
        cfg.mkdir()
        (cfg / "Septentrio_Mosaic-X5_4.15.cfg").write_text("login, essai, fictif, vide, vide\n")
        self.reussi(self.reprendre("--edition", "master", "--settings", str(source)))
        utilisateur = self.toml.parent / "secrets/septentrio-login"
        self.assertEqual(utilisateur.read_text().splitlines(), ["essai", "fictif"])
        self.assertNotIn("fictif", self.toml.read_text())
        self.assertEqual(utilisateur.stat().st_mode & 0o777, 0o600)
        self.assertFalse(list((self.r / "tmp").iterdir()))

    def test_reglages_prives(self):
        source = self.r / "reglages choisis.conf"
        source.write_text(SETTINGS.replace("ESSAIA", "CHOIX"))
        source.chmod(0o600)
        self.reussi(self.reprendre("--settings", str(source)))
        self.assertEqual(self.casters(), ["CHOIX", "ESSAIB"])
        self.assertFalse(list((self.r / "tmp").iterdir()))
        self.assertEqual(source.read_text(), SETTINGS.replace("ESSAIA", "CHOIX"))

    def test_reglages_refuses_avant_arret(self):
        source = self.r / "dossier-prive"
        source.mkdir(mode=0o700)
        lien = source / "lien"
        lien.symlink_to(self.r / "opt/rtkbase/settings.conf")
        gros = source / "gros"
        gros.write_bytes(b"X" * (4 * 1024 * 1024 + 1))
        for fichier in (source, lien, gros, source / "absent"):
            with self.subTest(fichier=fichier):
                avant = self.photo()
                p = self.reprendre("--settings", str(fichier))
                self.assertNotEqual(p.returncode, 0)
                self.assertIn("settings.conf", p.stderr)
                self.assertEqual(self.photo(), avant)
                self.assertEqual(self.en_service(), (sorted(SERVICES), False))

    def test_reprise_apres_premier_demarrage_sans_recepteur(self):
        """Le programme doit recevoir --replace même lorsque le fichier ne porte aucune chaîne."""
        self.toml.parent.mkdir(exist_ok=True)
        self.toml.write_text('version = 1\n[station]\nauto_receivers = true\n[api]\nlisten = "0.0.0.0:8080"\n')
        self.reussi(self.reprendre())
        self.assertEqual(self.casters(), ["ESSAIA", "ESSAIB"])
        self.assertEqual(self.en_service(), ([], True))
        self.assertFalse(self.toml.with_suffix(".toml.neuve").exists())

    def test_seconde_reprise_refusee_et_retour_possible(self):
        self.reussi(self.reprendre())
        self.assertEqual(self.casters(), ["ESSAIA", "ESSAIB"])
        self.assertEqual(self.en_service(), ([], True))
        with self.toml.open("a") as f:
            f.write("\n[ui]\n# réglage de l'exploitant\n")
        self.refuse(dit="sans --replace-rtkbase")
        self.refuse("--force", dit="--rollback")
        self.reussi(self.lancer("--rollback"))
        self.assertEqual(self.en_service(), (sorted(SERVICES), False))

    def test_mise_a_jour_du_guide(self):
        """Marche du guide : sans --replace-rtkbase, la configuration et le relevé sont gardés."""
        self.reussi(self.reprendre())
        avant = self.toml.read_bytes(), self.releve.read_bytes()
        self.reussi(self.lancer())
        self.assertEqual((self.toml.read_bytes(), self.releve.read_bytes()), avant)
        self.assertEqual(self.en_service(), ([], True))

    def test_nouvelle_reprise_apres_retour(self):
        self.reussi(self.reprendre())
        self.reussi(self.lancer("--rollback"))
        # Un caster que l'exploitant a arrêté lui-même depuis le retour ne bloque pas la reprise.
        for e in ("enabled", "active"):
            (self.r / f"sd/str2str_ntrip_B.{e}").unlink()
        self.reussi(self.reprendre())
        self.assertEqual(self.casters(), ["ESSAIA"])
        self.assertEqual(self.releve.read_text().split(), ["str2str_tcp", "str2str_ntrip_A", "rtkbase_web"])
        self.refuse(dit="déjà remplacé")

    def test_coupure_pendant_l_arret_de_rtkbase(self):
        """Coupure au milieu de l'arrêt des services : relevé complet, seconde reprise refusée."""
        (self.r / "coupure").write_text("str2str_ntrip_A")
        p = self.reprendre()
        self.assertEqual(p.returncode, -signal.SIGKILL, p.stdout + p.stderr)
        (self.r / "coupure").unlink()
        self.assertEqual(sorted(self.releve.read_text().split()), sorted(SERVICES))
        self.refuse(dit="déjà remplacé")
        self.reussi(self.lancer("--rollback"))
        self.assertEqual(self.en_service(), (sorted(SERVICES), False))

    def test_echec_au_demarrage_revient_a_rtkbase(self):
        (self.r / "panne").write_text("rtkc-station")
        p = self.reprendre()
        self.assertNotEqual(p.returncode, 0)
        self.assertEqual(self.en_service(), (sorted(SERVICES), False), p.stdout + p.stderr)
        (self.r / "panne").unlink()
        self.reussi(self.reprendre())
        self.assertEqual(self.casters(), ["ESSAIA", "ESSAIB"])

    def test_session_fermee_revient_a_rtkbase(self):
        (self.r / "session_fermee").write_text("")
        p = self.reprendre()
        self.assertNotEqual(p.returncode, 0)
        self.assertEqual(self.en_service(), (sorted(SERVICES), False), p.stdout + p.stderr)

    def test_sortie_fermee_revient_a_rtkbase(self):
        """Sortie du script fermée en route : le retour se fait quand même, en entier."""
        with subprocess.Popen(["cat"], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL) as lecteur:
            (self.r / "lecteur").write_text(str(lecteur.pid))
            p = self.reprendre(stdout=lecteur.stdin, stderr=lecteur.stdin)
        self.assertNotEqual(p.returncode, 0)
        self.assertEqual(self.en_service(), (sorted(SERVICES), False))

    def test_ctrl_c_repete_pendant_le_retour(self):
        """Ctrl-C au démarrage de la Station, puis encore pendant le retour : il va à son terme."""
        (self.r / "ctrl_c").write_text("")
        p = self.reprendre()
        self.assertNotEqual(p.returncode, 0)
        self.assertEqual(self.en_service(), (sorted(SERVICES), False), p.stdout + p.stderr)

    def test_ctrl_c_pendant_le_retour_recepteur_muet(self):
        self.recoit(False)
        (self.r / "outils/journalctl").write_text(f"#!/bin/sh\n: > {self.r}/ctrl_c\n")
        p = self.reprendre()
        self.assertNotEqual(p.returncode, 0)
        self.assertTrue((self.r / "ctrl_c").exists())
        self.assertEqual(self.en_service(), (sorted(SERVICES), False), p.stdout + p.stderr)

    def test_retour_incomplet(self):
        """Un service ne se relance plus : il est nommé, avec la marche à suivre, qui débloque."""
        self.reussi(self.reprendre())
        (self.r / "panne").write_text("str2str_ntrip_B")
        p = self.lancer("--rollback")
        for dit in ("non relancés : str2str_ntrip_B", "unmask", str(self.releve)):
            self.assertIn(dit, p.stderr)
        self.refuse(dit=f"retirer sa ligne de {self.releve}")
        self.releve.write_text(self.releve.read_text().replace("str2str_ntrip_B\n", ""))
        self.reussi(self.lancer("--rollback"))
        (self.r / "panne").unlink()
        self.reussi(self.reprendre())
        self.assertEqual(self.casters(), ["ESSAIA"])

    def test_serveur_rtcm_sans_caster(self):
        """Serveur RTCM seul : refus si la Station a des casters, reprise permise sinon."""
        rtcm = ["str2str_tcp", "str2str_rtcm_svr", "rtkbase_web"]
        self.reussi(self.reprendre())
        self.reussi(self.lancer("--rollback"))
        for services in (rtcm, [*rtcm, "str2str_file"]):
            with self.subTest(services):
                self.rtkbase(services)
                self.refuse(dit="aucun caster de RTKBase activé")
        self.assertEqual(self.casters(), ["ESSAIA", "ESSAIB"])
        self.rtkbase(rtcm)
        self.toml.unlink()
        for _ in range(2):   # la seconde trouve une Station avec son seul serveur RTCM
            self.reussi(self.reprendre())
            self.assertEqual(self.casters(), [])
            self.reussi(self.lancer("--rollback"))

    def test_recepteur_muet_revient_a_rtkbase(self):
        self.recoit(False)
        p = self.reprendre()
        self.assertEqual(p.returncode, 1, p.stdout + p.stderr)
        self.assertEqual(self.en_service(), (sorted(SERVICES), False))
        self.assertEqual(p.stdout.count("Retour à RTKBase"), 1, "un seul retour")
        self.recoit(True)
        self.reussi(self.reprendre())
        self.assertEqual(self.casters(), ["ESSAIA", "ESSAIB"])

    def test_sans_service_rtkbase(self):
        """Relevé déjà perdu par une ancienne version du script : la configuration reste."""
        self.reussi(self.reprendre())
        self.releve.write_text("")
        self.refuse(dit="aucun service RTKBase")
        self.rtkbase(["str2str_tcp", "rtkbase_web"])
        self.refuse(dit="aucun caster de RTKBase activé")

    def test_station_d_avant_le_renommage(self):
        """Relevé tenu par une Station d'avant le renommage : même refus, avant sa reprise."""
        self.assertIn(f"RTKC_ANCIEN_PREFIXE={ANCIEN}", INSTALL.read_text(encoding="utf-8"))
        self.rtkbase([])
        d = self.r / f"var/lib/{ANCIEN}-station-rtkbase"
        d.mkdir()
        (d / "services.before").write_text("str2str_tcp\n")
        (self.r / f"etc/{ANCIEN}-station").mkdir()
        self.refuse(dit="déjà remplacé")

    def test_listen(self):
        for listen, url in (("0.0.0.0:8081", "http://127.0.0.1:8081"), ("127.0.0.1:8080", "http://127.0.0.1:8080"),
                            ("192.0.2.5:8080", "http://192.0.2.5:8080"), ("[::]:8082", "http://[::1]:8082")):
            with self.subTest(listen):
                self.reussi(self.reprendre("--listen", listen))
                self.assertEqual(tomllib.loads(self.toml.read_text())["api"]["listen"], listen)
                self.assertIn(f"{url}/api/status", (self.r / "curl").read_text().split())
                self.assertEqual(self.casters(), ["ESSAIA", "ESSAIB"])
                self.reussi(self.lancer("--rollback"))
        for faux in ("8081", "localhost:80", '0.0.0.0:80"', "300.1.1.1:8080", "0.0.0.0:99999", "0.0.0.0:0",
                     "[1::2::3]:8080"):
            with self.subTest(faux):
                self.refuse("--listen", faux, dit="--listen")

    def test_page_vraiment_ecoutee(self):
        """Le vrai programme, lancé sur la configuration reprise, écoute l'adresse demandée."""
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        self.reussi(self.reprendre("--listen", f"127.0.0.1:{port}"))
        env = {"PATH": os.environ["PATH"], "STATION_CONFIG": str(self.toml),
               "STATION_BASE_DIR": str(self.r / "var/lib/rtkc-station")}
        # Ne jamais ouvrir un port de la machine qui exécute ce test.
        dev = self.r / "materiel-fictif"
        dev.mkdir()
        env.update(STATION_SERIAL_BY_ID=str(dev), STATION_SERIAL_BY_PATH=str(dev),
                   STATION_DEV_DIR=str(dev), STATION_SYS_DIR=str(dev))
        self.toml.write_text(self.toml.read_text().replace("/dev/ttyACM0", str(dev / "ttyACM0")))
        with (self.r / "journal").open("wb") as j:
            p = subprocess.Popen([str(PROGRAMME)], env=env, stdout=j, stderr=j)
        direct = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        try:
            fin = time.monotonic() + 30
            while True:
                try:
                    with direct.open(f"http://127.0.0.1:{port}/api/status", timeout=3) as rep:
                        self.assertEqual(rep.status, 200)
                    break
                except (urllib.error.URLError, OSError):
                    if p.poll() is not None or time.monotonic() > fin:
                        self.fail("la page n'écoute pas : " + (self.r / "journal").read_text()[-600:])
                    time.sleep(0.2)
        finally:
            p.terminate()
            p.wait(30)


if __name__ == "__main__":
    if PROGRAMME is None:
        sys.exit("usage : test-reprise-rtkbase.py <rtkc-station> [install.sh]")
    unittest.main()

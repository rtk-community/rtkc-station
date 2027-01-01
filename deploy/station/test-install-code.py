#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""install.sh : fin d'une installation neuve, première connexion à la page.

Une Station neuve crée sa configuration et ouvre directement son Accueil en local.
La 1.0.0-rc.2 demande un code écrit dans le journal, sur la ligne de l'assistant.

Défaut d'avant : l'assistant écrit sa ligne juste après le démarrage du service. Au premier essai, le
journal ne l'avait pas encore : grep ne trouvait rien et, sous « set -e » et « pipefail », le script
s'arrêtait avec le code 1, sans dire quoi ouvrir, alors que la Station était installée. Le code du
premier des deux démarrages, déjà remplacé, pouvait aussi être annoncé.

Prend le vrai morceau du script et l'exécute avec de faux journalctl, systemctl et sleep. Sans root
ni systemd.

Usage : python3 -I deploy/station/test-install-code.py"""
import pathlib
import re
import subprocess
import tempfile
import unittest

TEXTE = (pathlib.Path(__file__).resolve().parent / "install.sh").read_text(encoding="utf-8")
MORCEAU = re.search(r"^# --- première connexion : début.*?^# --- première connexion : fin ---\n", TEXTE, re.S | re.M).group(0)
REPLI = re.search(r"^# --- version sans prise.*?: début ---.*?^# --- version sans prise.*?: fin ---\n",
                  TEXTE, re.S | re.M).group(0)
NEUVE = 'version = 1\n[station]\nauto_receivers = true\n[api]\nlisten = "127.0.0.1:8080"\n'
CHAINE = NEUVE + '  [[ pipeline ]]  # récepteur\nid = "A"\n'
RTKC = r"""runuser() {
  [ "$1" = -u ] && [ "$2" = rtkc ] && [ "$3" = -- ] || exit 99
  shift 3
  "$@"
}
"""
AVEC_CODE = "assistant sur http://0.0.0.0:8080 — code ABCDE-FGHJK"
# Le faux journal rend l'ancien code (premier démarrage) à qui ne demande pas le démarrage en cours.
FAUX = r"""set -euo pipefail
journalctl() {
  echo x >> "$D/appels"
  case " $* " in *" _SYSTEMD_INVOCATION_ID=en-cours "*) ;; *) echo "assistant sur http://0.0.0.0:8080 — code VVVVV-22222" ;; esac
  if [ "$(wc -l < "$D/appels")" -gt "$VIDES" ]; then echo "$LIGNE"; fi
}
systemctl() { [ "$INVOCATION" != panne ] || return 1; echo "$INVOCATION"; }
sleep() { :; }
"""


def fin(vides, invocation="en-cours", ligne=AVEC_CODE, config=None):
    with tempfile.TemporaryDirectory() as d:
        if config is not None:
            (pathlib.Path(d) / "station.toml").write_text(config)
        script = 'D="$1"; ETC="$1"; VIDES="$2"; INVOCATION="$3"; LIGNE="$4"\n'
        p = subprocess.run(["bash", "-c", script + RTKC + FAUX + MORCEAU + "echo FIN\n",
                            "essai", d, str(vides), invocation, ligne], capture_output=True, text=True, timeout=30)
        if config is not None and (pathlib.Path(d) / "appels").exists():
            raise AssertionError("lecture inutile du journal avec une configuration")
        return p


class ProtectionRTKBase(unittest.TestCase):
    def installation(self, config, actif="str2str_tcp", image=False, ancien=False, separer=False, active=""):
        debut = TEXTE.index('if [ "$ACTION" = replace ]; then reprise_rtkbase_controler; fi')
        fin = TEXTE.index('case "$ACTION" in', debut)
        unites = re.search("^RTKBASE_UNITS=.*$", TEXTE, re.M).group()
        faux = r"""
set -euo pipefail
ETC=$1; ACTIF=$2; IMAGE=$3; ANCIEN=$4; SANS_REPRISE=$5; ACTIVE=$6
STATE=$ETC/services.before; A_STATE_DIR=$ETC/avant
A_ETC=$ETC/avant; A_COMPTE=rtkc; COMPTE=rtkc; ACTION=install
ancienne_station_presente() { [ "$ANCIEN" = 1 ]; }
systemctl() {
  [ "$2" = --quiet ] || exit 99
  case "$1" in
    is-enabled) [ "$3" = "$ACTIVE" ] ;;
    is-active) [ "$3" = "$ACTIF" ] ;;
    *) exit 99 ;;
  esac
}
die() { echo "$*" >&2; exit 1; }
"""
        with tempfile.TemporaryDirectory() as d:
            rep = pathlib.Path(d) / "avant" if ancien else pathlib.Path(d)
            rep.mkdir(exist_ok=True)
            if config is not None:
                (rep / "station.toml").write_text(config, encoding="utf-8")
            controle = re.search(r"^rtkbase_en_service\(\) \{.*?^\}\n", TEXTE, re.M | re.S).group()
            script = faux + controle + RTKC + unites + "\n" + TEXTE[debut:fin] + '\necho FIN\n'
            return subprocess.run(["bash", "-c", script, "essai", d, actif, str(int(image)), str(int(ancien)),
                                   str(int(separer)), active], capture_output=True, text=True, timeout=15)

    def test_refus_installation_neuve_si_rtkbase_actif(self):
        for config in (None, NEUVE, NEUVE + "# [[pipeline]]\n"):
            for actif in ("str2str_tcp", "rtkbase_receiver_streams", "rtkbase_web"):
                with self.subTest(config=config, actif=actif):
                    p = self.installation(config, actif)
                    self.assertEqual(p.returncode, 1, p.stdout + p.stderr)
                    self.assertIn("--replace-rtkbase", p.stderr)
                    self.assertIn(actif, p.stderr)

    def test_refus_si_rtkbase_arrete_mais_active_au_demarrage(self):
        p = self.installation(NEUVE, actif="", active="str2str_tcp")
        self.assertEqual(p.returncode, 1, p.stdout + p.stderr)
        self.assertIn("--replace-rtkbase", p.stderr)
        self.assertIn("str2str_tcp", p.stderr)

    def test_ne_bloque_ni_mise_a_jour_ni_image(self):
        for p in (self.installation(CHAINE), self.installation(CHAINE, ancien=True),
                  self.installation(None, actif=""), self.installation(None, image=True)):
            self.assertEqual(p.returncode, 0, p.stderr)
            self.assertEqual(p.stdout, "FIN\n")
        self.assertEqual(self.installation(CHAINE, ancien=True, separer=True).returncode, 1)


class RetourAncien(unittest.TestCase):
    def repli(self, config, code, avant=None):
        with tempfile.TemporaryDirectory() as d:
            rep = pathlib.Path(d)
            cfg = rep / "station.toml"
            copie = rep / "station.toml.neuve"
            cfg.write_text(config)
            if avant is not None:
                copie.write_text(avant)
            outil = rep / "station"
            outil.write_text('#!/bin/sh\n[ "$1" = --check ] && [ "$STATION_CONFIG" = "$0.toml" ] || exit 99\n'
                             'echo controle > "$0.verifie"\n' + f'exit {code}\n')
            outil.chmod(0o755)
            script = 'set -euo pipefail\nETC="$1"; BIN=station; IMAGE=0\ndie() { exit 1; }\n'
            p = subprocess.run(["bash", "-c", script + RTKC + REPLI.replace("/usr/local/bin/", "$ETC/"),
                                "essai", d], capture_output=True, text=True, timeout=30)
            self.assertEqual(p.returncode, int(code > 1), p.stdout + p.stderr)
            self.assertEqual((rep / "station.verifie").exists(), "pipeline" not in config)
            if avant is not None:
                self.assertEqual(copie.read_text(), avant)
                self.assertFalse(cfg.exists(), "le deuxième retour doit permettre le démarrage")
                sauvegardes = list(rep.glob("station.toml.neuve-*"))
                self.assertEqual(len(sauvegardes), 1)
                self.assertRegex(sauvegardes[0].name, r"^station\.toml\.neuve-\d{8}T\d{6}$")
                self.assertEqual(sauvegardes[0].read_text(), config)
                self.assertIn(str(sauvegardes[0]), p.stdout)
                # Même seconde au troisième passage. Ni le fichier d’origine ni les copies ne sont écrasés.
                nouveau = config + "# troisième passage\n"
                cfg.write_text(nouveau)
                date = rep / "date"
                date.write_text("#!/bin/sh\necho " + sauvegardes[0].name.split("-")[-1] + "\n")
                date.chmod(0o755)
                p = subprocess.run(["bash", "-c", script + 'PATH="$ETC:$PATH"\n' + RTKC +
                                    REPLI.replace("/usr/local/bin/", "$ETC/"), "essai", d],
                                   capture_output=True, text=True, timeout=30)
                self.assertEqual(p.returncode, 0, p.stderr)
                self.assertFalse(cfg.exists())
                self.assertEqual(copie.read_text(), avant)
                self.assertEqual(sauvegardes[0].read_text(), config)
                self.assertCountEqual([c.read_text() for c in rep.glob("station.toml.neuve-*")], [config, nouveau])
            elif "pipeline" not in config and code == 1:
                self.assertFalse(cfg.exists(), "l'ancien programme ne pourrait pas démarrer")
                self.assertEqual(copie.read_text(), config)
            else:
                self.assertEqual(cfg.read_text(), config)
                self.assertFalse(copie.exists())

    def test_refus_ancienne_version(self):
        self.repli(NEUVE, 1)
        self.repli(NEUVE, 0)
        self.repli(CHAINE, 1)
        self.repli(NEUVE + "# pipeline dans un commentaire\n", 1)

    def test_pas_decrasement_ou_de_renommage_sur_panne(self):
        self.repli(NEUVE, 1, "à conserver\n")
        self.repli(NEUVE, 127)


class PremiereConnexion(unittest.TestCase):
    def test_conseil_disque_une_fois(self):
        for config in (None, NEUVE):
            with self.subTest(configuration=config is not None):
                p = fin(0, config=config)
                self.assertEqual(p.returncode, 0, p.stderr)
                conseil = ("Pour limiter l’usure de la carte SD, nous conseillons un SSD sur le port USB 3 bleu "
                           "ou un NVMe pour les enregistrements et les calculs de position.")
                self.assertEqual(p.stdout.count(conseil), 1, p.stdout)

    def test_code_attendu(self):
        for vides in (0, 1, 9):
            with self.subTest(vides=vides):
                p = fin(vides)
                self.assertEqual(p.returncode, 0, p.stderr)
                self.assertIn("ouvrez cette adresse", p.stdout)
                self.assertIn("code de l'assistant : ABCDE-FGHJK\n", p.stdout)
                self.assertNotIn("VVVVV", p.stdout, "code d'un démarrage remplacé")
                self.assertNotIn("admin", p.stdout, "la 1.0.0-rc.2 n'a pas ce mot de passe")
                self.assertTrue(p.stdout.endswith("FIN\n"))

    def test_configuration_creee(self):
        for config in (NEUVE, CHAINE):
            p = fin(0, config=config)
            self.assertEqual(p.returncode, 0, p.stderr)
            self.assertEqual("ouvrez cette adresse" in p.stdout, config == NEUVE)
            self.assertNotIn("admin", p.stdout)
            self.assertNotIn("code", p.stdout)
            self.assertTrue(p.stdout.endswith("FIN\n"))

    def test_ligne_jamais_ecrite(self):
        p = fin(99)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertNotIn("admin", p.stdout)
        self.assertIn("journalctl -u rtkc-station | grep code", p.stdout)
        self.assertTrue(p.stdout.endswith("FIN\n"))

    def test_systemd_sans_identifiant(self):
        for invocation in ("", "panne"):
            p = fin(0, invocation)
            self.assertEqual(p.returncode, 0, p.stderr)
            self.assertIn("code de l'assistant : ABCDE-FGHJK\n", p.stdout)


if __name__ == "__main__":
    unittest.main()

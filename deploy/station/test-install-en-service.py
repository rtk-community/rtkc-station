#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""install.sh met vraiment en service la version demandée, même après une mise à jour par la page.

L'essai lance install.sh en entier sous une fausse racine (outils et préparation de
test-reprise-rtkbase.py), avec le vrai lanceur et la vraie Station : le faux systemctl la démarre pour de
vrai, sur 127.0.0.1, sans port série de la machine. Ni root, ni systemd, ni contact extérieur.
Usage : python3 deploy/station/test-install-en-service.py <rtkc-station> [install.sh]"""
import hashlib
import importlib.util
import json
import os
import pathlib
import socket
import sys
import unittest

ICI = pathlib.Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("reprise", ICI / "test-reprise-rtkbase.py")
R = importlib.util.module_from_spec(spec)
spec.loader.exec_module(R)
POSEE = "9.9.9-essai"

# Le service de la Station est un vrai processus ; tout le reste passe au faux systemctl d'origine.
SYSTEMCTL = r"""#!/bin/bash
P=@R@/station.pid
pid() { local p; p=$(cat "$P" 2>/dev/null) && kill -0 "$p" 2>/dev/null && ! grep -q '^State:.*Z' "/proc/$p/status" && echo "$p"; }
arreter() { local p; p=$(pid) || return 0; kill "$p"; for _ in $(seq 400); do pid >/dev/null || return 0; /usr/bin/sleep .05; done; kill -9 "$p"; }
demarrer() {
  pid >/dev/null && return 0
  local U=@R@/etc/systemd/system/rtkc-station.service e=()
  mapfile -t e < <(sed -n 's/^Environment=//p' "$U")
  # Jamais sur les fichiers de la machine qui joue l'essai.
  [[ " ${e[*]}" == *" STATION_CONFIG=@R@/"* && " ${e[*]}" == *" STATION_BASE_DIR=@R@/"* ]] || exit 1
  # shellcheck disable=SC2046
  setsid env -i --default-signal=INT,TERM,HUP PATH="$PATH" "${e[@]}" STATION_SERIAL_BY_ID=@R@/vide STATION_SERIAL_BY_PATH=@R@/vide \
    STATION_DEV_DIR=@R@/vide STATION_SYS_DIR=@R@/vide $(sed -n 's/^ExecStart=//p' "$U") >> @R@/journal 2>&1 < /dev/null &
  echo $! > "$P"
}
case " $* " in
  *" show "*MainPID*) pid || echo 0; exit 0 ;;
  *" stop rtkc-station "*) arreter; [ ! -e @R@/ctrl_c ] || kill -INT 0; exit 0 ;;
  *" enable --now rtkc-station "*|*" start rtkc-station "*) demarrer; exit 0 ;;
  *" restart rtkc-station "*) arreter; demarrer; exit 0 ;;
esac
exec @R@/outils/systemctl-simple "$@"
"""


def empreinte(f):
    return hashlib.sha256(pathlib.Path(f).read_bytes()).hexdigest()


class EnService(unittest.TestCase):
    lancer, signaux_par_defaut, rtkbase, recoit = (R.RepriseRtkbase.lancer, staticmethod(R.RepriseRtkbase.signaux_par_defaut),
                                                   R.RepriseRtkbase.rtkbase, R.RepriseRtkbase.recoit)

    def setUp(self):
        R.RepriseRtkbase.setUp(self)
        self.rtkbase([])
        o = self.r / "outils"
        (o / "systemctl").rename(o / "systemctl-simple")
        (o / "systemctl").write_text(SYSTEMCTL.replace("@R@", str(self.r)))
        (o / "systemctl").chmod(0o755)
        (o / "sleep").write_text("#!/bin/sh\nexec /usr/bin/sleep .1\n")
        (self.r / "vide").mkdir()
        # L'unité du paquet porte les chemins du système : déplacés aussi, la Station de l'essai n'en sort pas.
        unite = self.r / "paquet/rtkc-station.service"
        unite.write_text(R.re.sub(r"(?<=[=\- ])/(?=(etc|var/lib|usr/local)/)", f"{self.r}/", unite.read_text()))
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        self.toml = self.r / "etc/rtkc-station/station.toml"
        self.toml.parent.mkdir()
        self.toml.write_text(f'version = 1\n[station]\nname = "Essai"\n[api]\nlisten = "127.0.0.1:{port}"\n[[pipeline]]\nid = "base"\n'
                             f'[[pipeline.input]]\nkind = "serial"\ndevice = "{self.r}/vide/recepteur"\nbaud = 115200\n')
        # Deux versions : le même programme, un octet de plus à la fin (sans effet, empreinte différente).
        self.ancien, self.neuf = self.r / "ancien", self.r / "neuf"
        for k, f in enumerate((self.ancien, self.neuf)):
            f.write_bytes(self.programme.read_bytes() + bytes([k + 1]))
            f.chmod(0o755)
        self.bin = self.r / "var/lib/rtkc-station/bin"
        self.addCleanup(self.systemctl, "stop", "rtkc-station")

    programme = R.PROGRAMME

    def systemctl(self, *a):
        env = {"PATH": f"{self.r}/outils:{os.environ['PATH']}"}
        return R.subprocess.run([str(self.r / "outils/systemctl"), *a], env=env, capture_output=True, text=True, timeout=60,
                                start_new_session=True)

    def installer(self, programme):
        self.addCleanup(setattr, R, "PROGRAMME", R.PROGRAMME)
        R.PROGRAMME = programme
        return self.lancer()

    def qui_tourne(self):
        """Empreinte du programme du service, une fois le lanceur passé (contrôle, puis script, puis Station)."""
        for _ in range(200):
            pid = self.systemctl("show", "rtkc-station", "-p", "MainPID", "--value").stdout.strip()
            self.assertNotEqual(pid, "0", self.journal())
            proc = pathlib.Path(f"/proc/{pid}")
            # Même ligne de commande avant et après : le programme n'a pas changé pendant la lecture.
            avant = (proc / "cmdline").read_bytes()
            nom, somme = (proc / "exe").resolve().name, empreinte(proc / "exe")
            if avant and avant == (proc / "cmdline").read_bytes() and b"station-launcher.sh" not in avant \
                    and nom.startswith(("rtkc-station", "ancien", "neuf")):
                return somme
            R.time.sleep(.05)
        self.fail("lanceur bloqué : " + self.journal())

    def journal(self):
        f = self.r / "journal"
        return f.read_text(errors="replace")[-1500:] if f.exists() else ""

    def poser(self, attente=False):
        """La page a posé la nouvelle version, qui tourne ; `attente` : pas encore confirmée."""
        self.assertEqual(self.installer(self.ancien).returncode, 0, self.journal())
        self.assertEqual(self.qui_tourne(), empreinte(self.ancien))
        d = self.bin / POSEE
        d.mkdir()
        R.shutil.copy2(self.neuf, d / "rtkc-station")
        (self.bin / "current").symlink_to(POSEE)
        if attente:
            (self.bin / "pending.json").write_text(json.dumps({
                "update_id": 0, "origin": "manual", "version": POSEE, "attempts": 0, "confirm_within_s": 300,
                "sha256": empreinte(self.neuf), "applied_at_utc": R.time.strftime("%Y-%m-%dT%H:%M:%S+00:00", R.time.gmtime())}))
        self.systemctl("restart", "rtkc-station")
        self.assertEqual(self.qui_tourne(), empreinte(self.neuf), self.journal())

    def test_version_d_avant_redemandee(self):
        for attente in (False, True):
            with self.subTest(attente=attente):
                if attente:
                    self.doCleanups()
                    self.setUp()
                self.poser(attente)
                reglages = self.toml.read_bytes()
                p = self.installer(self.ancien)
                self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
                self.assertIn("en service", p.stdout)
                self.assertEqual(self.qui_tourne(), empreinte(self.ancien), "la version demandée ne tourne pas")
                self.assertFalse((self.bin / "pending.json").exists())
                self.assertEqual(len(list((self.bin / "history").glob("*-pending-replaced-*.json"))), int(attente))
                self.assertTrue((self.bin / POSEE / "rtkc-station").exists(), "la version posée reste sur le disque")
                self.assertEqual(self.toml.read_bytes(), reglages)
                # Elle reste en service aux démarrages suivants.
                self.systemctl("restart", "rtkc-station")
                self.assertEqual(self.qui_tourne(), empreinte(self.ancien))

    def test_coupure_entre_les_deux_remplacements(self):
        """Interrompre la copie de l'installateur avant le second renommage, quel que soit leur ordre."""
        self.poser(attente=True)
        avant = json.loads((self.bin / "pending.json").read_text())["attempts"]
        script = self.r / "paquet/install.sh"
        texte = script.read_text()
        second = max(texte.index('mv -fT -- "$b/pending.json" "$h"'),
                     texte.index('mv -fT -- "$t" "$b/installed.sha256"'))
        script.write_text(texte[:second] + 'echo coupure-simulee >&2; exit 1\n    ' + texte[second:])
        # Le chemin d'échec de l'installateur redémarre le service avec le vrai lanceur.
        p = self.installer(self.ancien)
        self.assertNotEqual(p.returncode, 0)
        self.assertIn("coupure-simulee", p.stderr)
        self.assertEqual(self.qui_tourne(), empreinte(self.neuf))
        attente = self.bin / "pending.json"
        self.assertTrue(attente.exists(), "version non confirmée relancée sans surveillance")
        self.assertEqual(json.loads(attente.read_text())["attempts"], avant + 1)

    def test_interruption_pendant_le_changement(self):
        """Ctrl-C pendant que la Station est arrêtée : la version demandée démarre quand même."""
        self.poser()
        (self.r / "ctrl_c").write_text("")
        self.installer(self.ancien)
        (self.r / "ctrl_c").unlink()
        self.assertEqual(self.qui_tourne(), empreinte(self.ancien))

    def test_echec_dit_quand_la_station_ne_demarre_pas(self):
        self.poser()
        # Un fichier de réglages refusé ne suffit pas : la Station démarre pour le dire dans sa page.
        casse = self.r / "casse"
        casse.write_text(f'#!/bin/sh\ncase " $* " in *" --launcher-guard "*) echo casse >&2; exit 1 ;; esac\nexec {self.ancien} "$@"\n')
        casse.chmod(0o755)
        p = self.installer(casse)
        self.assertNotEqual(p.returncode, 0, p.stdout)
        self.assertNotIn("en service :", p.stdout)
        self.assertIn("ne tourne pas", p.stderr)

    def test_dossier_des_versions_remplace_par_un_lien(self):
        """La Station garde la version posée, et l'échec est dit."""
        self.poser()
        ailleurs = self.r / "ailleurs"
        self.bin.rename(ailleurs)
        self.bin.symlink_to(ailleurs)
        avant = (ailleurs / "installed.sha256").read_bytes()
        p = self.installer(self.ancien)
        self.assertNotEqual(p.returncode, 0, p.stdout)
        self.assertIn("version demandée n'est pas lancée", p.stderr)
        self.assertEqual((ailleurs / "installed.sha256").read_bytes(), avant)


if __name__ == "__main__":
    if R.PROGRAMME is None:
        sys.exit("usage : test-install-en-service.py <rtkc-station> [install.sh]")
    unittest.main()

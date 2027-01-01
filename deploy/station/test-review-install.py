#!/usr/bin/env python3
"""Local unprivileged regressions. No real installer, sudo, systemd or receiver."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent

class InstallReview(unittest.TestCase):
    def test_backup_has_no_root_writes_or_root_check(self):
        source = (HERE / "mettre-a-jour.sh").read_text()
        block = source.split('say "3.')[1].split('say "5.')[0]
        block = 'say "3.' + block
        # Nettoyage de sortie du script (dossier de contrôle, dossier privé de l'archive vérifiée) :
        # posé en tête du vrai script, repris tel quel.
        debut = source.index('PRIVE=""\nCHK=""\ncleanup_chk()')
        nettoyage = source[debut:source.index("trap cleanup_chk EXIT\n", debut) + len("trap cleanup_chk EXIT\n")]
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            config = root / "config"
            config.write_text("synthetic fixture")
            fake = root / "candidate"
            fake.write_text('#!/bin/sh\n[ "$1" = --version ] && exit 0\n[ "$1" = --config ] && [ "$3" = --check ]\n')
            fake.chmod(0o700)
            script = r"""set -euo pipefail
say() { :; }
die() { echo "$*" >&2; exit 1; }
sudo() {
  case "$1" in
    mktemp|chmod|install|rm) "$@"; return ;;
  esac
  [ "$1" = runuser ] && [ "$2" = -u ] && [ "$3" = rtkc ] && [ "$4" = -- ] || exit 99
  shift 4
  "$@"
}
NEW="$1/candidate"; CONF="$1/config"; HOME="$1"; STAMP=fixture; BIN=absent-fixture
LAUNCHER="$1/en-place/station-launcher.sh"; UNIT="$1/en-place/rtkc-station.service"
HERE="$1/paquet"; mkdir -p "$HERE"; echo kit > "$HERE/install.sh"
# Source des fichiers installés : le dossier du paquet, ou l'archive vérifiée (ici le dossier).
SRC="$HERE"
# Fausse racine du script (MAJ_RACINE) : dossier de contrôle et programme en service y restent.
R="$1"; mkdir -p "$R/var/tmp"; EN_SERVICE="$R/usr/local/bin/$BIN"
""" + nettoyage + block
            (root / "en-place").mkdir()
            (root / "en-place/station-launcher.sh").write_text("lanceur en service\n")
            (root / "en-place/rtkc-station.service").write_text("service en service\n")
            (root / "paquet").mkdir()
            (root / "paquet/station-launcher.sh").write_text("lanceur du paquet\n")
            subprocess.run(["bash", "-c", script, "fixture", d], check=True)
            saved = list(root.glob("station-avant-maj-*/station.toml"))
            self.assertEqual(len(saved), 1)
            self.assertEqual(saved[0].read_text(), "synthetic fixture")
            self.assertEqual(saved[0].stat().st_mode & 0o777, 0o600)
            self.assertFalse(list(root.glob("config.avant*")))
            # Paquet gardé ; dossier de contrôle effacé.
            self.assertEqual(len(list(root.glob("station-avant-maj-*/kit/install.sh"))), 1)
            self.assertFalse(list(Path("/var/tmp").glob("rtkc-maj.*")))
            self.assertFalse(list((root / "var/tmp").iterdir()))
            # Lanceur et service EN PLACE gardés avec le programme (pas ceux du paquet), et
            # script de retour arrière écrit à côté, privé.
            save = saved[0].parent
            self.assertEqual((save / "station-launcher.sh").read_text(), "lanceur en service\n")
            self.assertEqual((save / "rtkc-station.service").read_text(), "service en service\n")
            rollback = save / "retour-arriere.sh"
            self.assertEqual(rollback.stat().st_mode & 0o077, 0)
            text = rollback.read_text()
            self.assertIn("BIN=absent-fixture\n", text)
            self.assertIn(f"CONF={config}\n", text)
            self.assertNotIn("install.sh", text)
            subprocess.run(["bash", "-n", str(rollback)], check=True)

    def rollback_fixture(self, root, current_config):
        """Faux système sous `root` après une mise à jour, et script de retour arrière tel que
        mettre-a-jour.sh l'écrit. L'ancien programme (factice) refuse la clé « tagline »."""
        source = (HERE / "mettre-a-jour.sh").read_text()
        body = source.split("  cat <<'RETOUR'\n")[1].split("\nRETOUR\n")[0]
        save = root / "home/station-avant-maj"
        save.mkdir(parents=True)
        system = {
            "bin": root / "usr/local/bin/station-fixture",
            "launcher": root / "usr/local/libexec/rtkc/station-launcher.sh",
            "unit": root / "etc/systemd/system/rtkc-station.service",
            "config": root / "etc/rtkc-station/station.toml",
        }
        for path in system.values():
            path.parent.mkdir(parents=True, exist_ok=True)
        (root / "var/tmp").mkdir(parents=True)
        old = '#!/bin/sh\n[ "$1" = --version ] && { echo "ancien 0.1.0"; exit 0; }\n' \
              '[ "$1" = --config ] && [ "$3" = --check ] && ! grep -q tagline "$2"\n'
        (save / "station-fixture").write_text(old)
        (save / "station-fixture").chmod(0o755)
        (save / "station-launcher.sh").write_text("lanceur d'avant\n")
        (save / "rtkc-station.service").write_text("service d'avant\n")
        (save / "station.toml").write_text("name = 'avant'\n")
        system["bin"].write_text("#!/bin/sh\necho nouveau\n")
        system["launcher"].write_text("lanceur du nouveau paquet\n")
        system["unit"].write_text("service du nouveau paquet\n")
        system["config"].write_text(current_config)
        (save / "retour-arriere.sh").write_text(
            f"BIN=station-fixture\nCONF={system['config']}\n"
            f"LAUNCHER={system['launcher']}\nUNIT={system['unit']}\n" + body + "\n")
        # Doublures : pas de root, pas de systemd ; les chemins système vont sous `root`.
        prelude = r"""
ROOT="$1"; LOG="$1/appels"; shift
place() { case "$1" in /usr/local/*|/var/tmp/*) printf '%s%s' "$ROOT" "$1" ;; *) printf '%s' "$1" ;; esac; }
id() { echo 0; }
sleep() { :; }
curl() { return 0; }
systemctl() {
  printf 'systemctl %s\n' "$*" >> "$LOG"
  case "$1" in show) echo "STATION_LISTEN=0.0.0.0:8080" ;; esac
}
runuser() { [ "$1" = -u ] && [ "$2" = rtkc ] && [ "$3" = -- ] || exit 99; shift 3; "$@"; }
mktemp() { command mktemp -d "$(place "$2")"; }
install() {
  local a=() skip=0
  for x in "$@"; do
    if [ "$skip" = 1 ]; then skip=0; continue; fi
    if [ "$x" = -o ]; then skip=1; continue; fi
    a+=("$(place "$x")")
  done
  command install "${a[@]}"
}
mv() { local a=(); for x in "$@"; do a+=("$(place "$x")"); done; command mv "${a[@]}"; }
"""
        script = prelude + f'source "{save}/retour-arriere.sh"\n'
        def run(*arguments):
            return subprocess.run(["bash", "-c", script, "fixture", str(root), *arguments],
                                  capture_output=True, text=True)
        return save, system, run

    def test_rollback_restores_program_launcher_and_unit_together(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            save, system, run = self.rollback_fixture(root, "name = 'du moment'\n")
            # « /usr/local/bin/… » du script est replacé sous root par les doublures.
            result = run()
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(system["bin"].read_text(), (save / "station-fixture").read_text())
            self.assertEqual(system["launcher"].read_text(), "lanceur d'avant\n")
            self.assertEqual(system["unit"].read_text(), "service d'avant\n")
            self.assertEqual(system["bin"].stat().st_mode & 0o777, 0o755)
            self.assertEqual(system["launcher"].stat().st_mode & 0o777, 0o755)
            # Configuration du moment gardée ; un seul redémarrage, après le rechargement.
            self.assertEqual(system["config"].read_text(), "name = 'du moment'\n")
            calls = (root / "appels").read_text().splitlines()
            self.assertEqual(calls[:2], ["systemctl daemon-reload", "systemctl restart rtkc-station"])
            self.assertNotIn("systemctl stop rtkc-station", calls)
            self.assertIn("Retour fait", result.stdout)
            self.assertFalse(list((root / "var/tmp").iterdir()))
            self.assertFalse(list(root.glob("**/*.retour")))

    def test_rollback_changes_nothing_when_old_program_refuses_current_config(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            save, system, run = self.rollback_fixture(root, "name = 'du moment'\ntagline = 'nouvelle clé'\n")
            result = run()
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("--config", result.stderr)
            self.assertIn("rien n'a été changé", result.stderr)
            self.assertEqual(system["bin"].read_text(), "#!/bin/sh\necho nouveau\n")
            self.assertEqual(system["launcher"].read_text(), "lanceur du nouveau paquet\n")
            self.assertEqual(system["unit"].read_text(), "service du nouveau paquet\n")
            self.assertIn("tagline", system["config"].read_text())
            self.assertFalse((root / "appels").exists())
            self.assertFalse(list((root / "var/tmp").iterdir()))
            # Avec --config : le station.toml d'avant revient, celui du moment est gardé à côté.
            result = run("--config")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(system["config"].read_text(), "name = 'avant'\n")
            self.assertEqual(system["config"].stat().st_mode & 0o777, 0o600)
            kept = list(system["config"].parent.glob("station.toml.avant-retour-*"))
            self.assertEqual(len(kept), 1)
            self.assertIn("tagline", kept[0].read_text())
            self.assertEqual(system["launcher"].read_text(), "lanceur d'avant\n")
            self.assertEqual(system["unit"].read_text(), "service d'avant\n")
            self.assertEqual(run("--autre").returncode, 1)

    def test_secrets_link_is_refused_without_changing_target(self):
        source = (HERE / "install.sh").read_text()
        block = source.split('# All operations below')[1].split('install -m 0755')[0]
        block = '# All operations below' + block
        with tempfile.TemporaryDirectory() as d:
            root = Path(d); etc = root / "etc"; etc.mkdir()
            outside = root / "outside"; outside.mkdir(mode=0o755)
            (etc / "secrets").symlink_to(outside)
            script = r"""set -euo pipefail
runuser() { [ "$1" = -u ] && [ "$2" = rtkc ] && [ "$3" = -- ] || exit 99; shift 3; "$@"; }
die() { exit 78; }
ETC="$1"
""" + block
            result = subprocess.run(["bash", "-c", script, "fixture", str(etc)])
            self.assertEqual(result.returncode, 78)
            self.assertEqual(outside.stat().st_mode & 0o777, 0o755)
            (etc / "secrets").unlink()
            subprocess.run(["bash", "-c", script, "fixture", str(etc)], check=True)
            self.assertEqual((etc / "secrets").stat().st_mode & 0o777, 0o700)

    def test_import_requires_service_identity_and_preserves_failure(self):
        source = (HERE / "install.sh").read_text()
        block = source.split('  # Import only with the service identity:')[1].split('  echo\n')[0]
        self.assertNotIn('chown', block)
        self.assertNotIn('systemctl', block)
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            settings = root / 'settings'; settings.write_text('synthetic only')
            witness = root / 'witness'; witness.write_text('unchanged')
            config = root / 'station.toml'; config.symlink_to(witness)
            script = r"""set -euo pipefail
SETTINGS="$1/settings"; ETC="$1"; BIN=fixture; args=(--config "$1/station.toml" --import-rtkbase "$SETTINGS")
die() { exit 78; }
runuser() {
  [ "$1" = -u ] && [ "$2" = rtkc ] && [ "$3" = -- ] || exit 99
  shift 3
  if [ "$1" = test ]; then "$@"; return; fi
  [ "$1" = /usr/local/bin/fixture ] || exit 98
  printf 'service-import\n' >> "$ETC/calls"
  return 3
}
""" + '  # Import only with the service identity:' + block
            result = subprocess.run(['bash','-c',script,'fixture',d], capture_output=True)
            self.assertEqual(result.returncode,78)
            self.assertEqual((root/'calls').read_text(),'service-import\n')
            self.assertEqual(witness.read_text(),'unchanged')
            settings.unlink(); (root/'calls').unlink()
            result = subprocess.run(['bash','-c',script,'fixture',d], capture_output=True)
            self.assertEqual(result.returncode,78)
            self.assertFalse((root/'calls').exists())

    def test_rollback_sans_services_preserve_la_station(self):
        source = (HERE / "install.sh").read_text()
        debut = source.index("# --- Retour à RTKBase")
        extrait = source[debut:source.index('if [ "$ACTION" = uninstall ]', debut)]
        with tempfile.TemporaryDirectory() as d:
            etat = Path(d) / "services.before"
            for contenu in (None, "", "\n", "str2str_tcp\ninconnu\n", "str2str_tcp str2str_ntrip_A\n"):
                with self.subTest(contenu=contenu):
                    if contenu is not None:
                        etat.write_text(contenu)
                    actif = Path(d) / "actif"
                    active = Path(d) / "active"
                    for f in (actif, active):
                        f.touch()
                    prelude = r'''set -euo pipefail
ACTION=rollback; STATE="$1/services.before"; RENDU="$1/rendu"
RTKBASE_UNITS="str2str_tcp str2str_ntrip_A"
say() { :; }
warn() { echo "$*" >&2; }
die() { warn "$*"; exit 1; }
d="$1"
systemctl() { rm -f "$d/actif" "$d/active"; }
'''
                    p = subprocess.run(["bash", "-c", prelude + extrait, "install.sh", d],
                                       capture_output=True, text=True)
                    self.assertTrue(actif.exists() and active.exists())
                    self.assertFalse((Path(d) / "rendu").exists())
                    self.assertNotEqual(p.returncode, 0)
                    self.assertIn("--version", p.stderr)

    def test_root_snapshot_not_service_owned(self):
        source = (HERE / "install.sh").read_text()
        self.assertIn('STATE_DIR=/var/lib/rtkc-station-rtkbase', source)
        self.assertIn('trusted_parent "$STATE_DIR"', source)
        self.assertIn('case " $RTKBASE_UNITS "', source)
        self.assertNotIn('STATE="$VAR/', source)

if __name__ == "__main__":
    unittest.main()

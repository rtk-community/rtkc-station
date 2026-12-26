# SPDX-License-Identifier: AGPL-3.0-or-later
"""Essais de publication, sans réseau ni clé de production."""
import io
import os
import shlex
import platform
import json
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SIGN = [sys.executable, "-I", str(ROOT / "tools/signature_publication.py")]


def launcher(p, f, archive, driver, native):
    """Le lanceur et l'installation sont ceux du produit. Seul le réseau est remplacé."""
    for mode in ("good", "crash", "cut", "copy", "current", "previous"):
        root = p/mode
        root.mkdir()
        cmd = [driver, f, p/"test.pub", p/"autre.pub", archive]
        env = dict(os.environ, STATION_BASE_DIR=str(root))
        launch = [native, "--launcher-guard", ROOT/"deploy/station/station-launcher.sh", driver]
        def boot(fail=False):
            return subprocess.run(launch, env=dict(env, FAIL_START=str(int(fail))),
                                  cwd=root, capture_output=True, timeout=15)
        before = boot()
        assert before.returncode == 0 and b"RTKC Station " in before.stdout, before.stderr
        if mode in ("copy", "current", "previous"):
            sha = json.loads(f.read_text())["manifest"]["sha256"]
            partial = root/"bin"/("2.0.0-"+sha[:8])
            partial.mkdir(parents=True, exist_ok=True)
            (partial/"rtkc-station").write_bytes(b"partial")
            if mode != "copy":
                (root/"bin"/mode).symlink_to(partial.name)
            else:
                unrelated = root/"outside"
                unrelated.mkdir()
                (unrelated/"rtkc-station").write_bytes(b"keep")
                (root/"bin/.essai-link").symlink_to(unrelated)
        r = subprocess.run(cmd+[mode], cwd=root, timeout=25)
        assert r.returncode == (70 if mode == "cut" else 0), r
        if mode in ("current", "previous"):
            assert (partial/"rtkc-station").read_bytes() == b"partial"
            assert os.readlink(root/"bin"/mode) == partial.name
            assert not (root/"bin/pending.json").exists()
        elif mode == "cut":
            assert boot().stdout == before.stdout and not (root/"bin/pending.json").exists()
            assert list((root/"bin").glob(".essai-*"))
            subprocess.run(cmd+["good"], cwd=root, check=True, timeout=25)
            assert not list((root/"bin").glob(".essai-*"))
            assert b"2.0.0" in boot().stdout
        elif mode in ("good", "copy"):
            if mode == "copy":
                assert (unrelated/"rtkc-station").read_bytes() == b"keep"
            r = boot()
            assert r.returncode == 0 and b"2.0.0" in r.stdout, (r.stdout, r.stderr)
        else:
            for _ in range(3):
                r = boot(True)
                assert r.returncode == 42, (r.returncode, r.stdout, r.stderr)
            r = boot(True)
            assert r.returncode == 0 and r.stdout == before.stdout, (r.stdout, r.stderr)
            assert (root/"bin/rollback.json").is_file()
            subprocess.run(cmd+["rollback"], cwd=root, check=True, timeout=15)
            subprocess.run(cmd+["good"], cwd=root, check=True, timeout=25)
            assert b"2.0.0" in boot().stdout
        print("lanceur", mode, "OK")


def test():
    key = (ROOT/"deploy/station/cle-publication.pub").read_text().strip()
    for name in ("deploy/station/install.sh", "deploy/station/mettre-a-jour.sh", "c_port/station-paquet/mettre-a-jour.sh",
                 "c_port/station-majour/src/st_enligne.c"):
        assert key in (ROOT / name).read_text(), name
    with tempfile.TemporaryDirectory() as d:
        p = Path(d)
        for k in ("test", "autre"):
            subprocess.run(["openssl", "genpkey", "-algorithm", "Ed25519", "-out", p/k], check=True)
            (p/(k+".pub")).write_bytes(subprocess.check_output(SIGN+["cle-publique", "--cle-privee", p/k]))
        prog = b"programme factice\n"
        real = len(sys.argv) >= 4 and platform.machine() == "x86_64"
        if real:
            src = p/"programme.c"
            src.write_text('#include <stdio.h>\n#include <stdlib.h>\nint main(void){'
                           'if(getenv("FAIL_START") && *getenv("FAIL_START")==49)return 42;'
                           'puts("RTKC Station 2.0.0");return 0;}\n')
            subprocess.run(["gcc-14", "-std=c23", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
                            "-Os", "-s", src, "-o", p/"programme"], check=True)
            prog = (p/"programme").read_bytes()
        for cpu in ("aarch64", "armv7", "x86_64"):
            base = f"rtkc-station-c-2.0.0-{cpu}-unknown-linux-musl"+("eabihf" if cpu == "armv7" else "")
            with tarfile.open(p/(base+".tar.gz"), "w:gz") as t:
                info = tarfile.TarInfo(base+"/rtkc-station")
                info.size = len(prog)
                t.addfile(info, io.BytesIO(prog))
        notes = p/"notes.json"
        cmd = SIGN+["manifestes", "--version", "2.0.0", "--notes", notes, "--dossier", p,
                    "--cle-privee", p/"test", "--cle-publique", p/"test.pub"]
        notes.write_text("{}")
        r = subprocess.run(cmd, capture_output=True)
        assert r.returncode and "gravité" in r.stderr.decode(), r.stderr
        notes.write_text(json.dumps(dict(severity="security", fr=["Défaut corrigé."], en=["Fix."])))
        subprocess.run(cmd, check=True)
        files = sorted(p.glob("*.manifest.json"))
        assert len(files) == 3
        for f in files:
            assert f.stat().st_size <= 6000
            body = json.loads(f.read_text())["manifest"]
            assert f.name == "rtkc-station-"+body["arch"]+".manifest.json"
            assert body["size"] == len(prog) and body["severity"] == "security"
            if sys.argv[1:]:
                archive = next(p.glob("rtkc-station-c-2.0.0-"+body["arch"].split("-")[0]+"-*.tar.gz"))
                subprocess.run(shlex.split(os.environ.get("ST_RUN", ""))+[sys.argv[1], f, p/"test.pub", p/"autre.pub", archive], cwd=p, check=True)
                if real and body["arch"] == "x86_64-musl":
                    launcher(p, f, archive, *sys.argv[2:4])
        if real:
            assert any("x86_64-musl" in f.name for f in files)
        print("3 manifestes vérifiés")


if __name__ == "__main__":
    test()

# SPDX-License-Identifier: AGPL-3.0-or-later
"""Essais de publication, sans réseau ni clé de production."""
import io
import json
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SIGN = [sys.executable, "-I", str(ROOT / "tools/signature_publication.py")]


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
                subprocess.run([sys.argv[1], f, p/"test.pub", p/"autre.pub", archive], cwd=p, check=True)
        print("3 manifestes vérifiés")


if __name__ == "__main__":
    test()

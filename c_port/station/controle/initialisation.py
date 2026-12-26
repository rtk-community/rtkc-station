# SPDX-License-Identifier: AGPL-3.0-or-later
"""Premier démarrage avec une doublure de serve et une panne d'écriture injectée."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

cli = [*shlex.split(sys.argv[2]), str(Path(sys.argv[1]).resolve())]
servi = 77


def lancer(code, *options, **env):
    variables = dict(PATH=os.environ["PATH"], STATION_CONFIG=str(cfg), **env)
    p = subprocess.run([*cli, *options], env=variables, cwd=rep, text=True, capture_output=True, timeout=60)
    assert p.returncode == code, (code, p.returncode, p.stdout, p.stderr)
    return p.stderr


with tempfile.TemporaryDirectory() as dossier:
    rep = Path(dossier)
    cfg = rep / "configuration" / "station.toml"
    marque = cfg.with_name("demarrage.json")

    # Même le dossier ne doit pas être créé si l'adresse est invalide.
    for adresse in ("", "station:8080", "127.0.0.1:65536", '127.0.0.1:80"\n[hub]\n'):
        assert "STATION_LISTEN" in lancer(1, STATION_LISTEN=adresse)
        assert not cfg.parent.exists()
    lancer(1, "--check")
    assert not cfg.parent.exists()

    assert "station.toml" in lancer(1, ESSAI_PUBLICATION="coupure")
    assert not cfg.exists() and marque.read_bytes() == b'{"masque":false}\n'
    inode = marque.stat().st_ino
    lancer(servi, STATION_LISTEN="[::1]:23456")
    assert marque.stat().st_ino == inode
    contenu = b'version = 1\n[station]\nauto_receivers = true\n[api]\nlisten = "[::1]:23456"\n'
    assert cfg.read_bytes() == contenu
    for fichier in (cfg, marque):
        assert fichier.stat().st_mode & 0o777 == 0o600
    lancer(0, "--check")

    # Une configuration déjà en place prime sur STATION_LISTEN et ne recrée pas la marque.
    marque.unlink()
    lancer(servi, STATION_LISTEN="adresse invalide")
    assert cfg.read_bytes() == contenu and not marque.exists()
    cfg.unlink()
    assert "station.toml" in lancer(1, ESSAI_PUBLICATION="concurrence")
    assert cfg.read_bytes() == b"fichier concurrent\n"
    cfg.unlink()
    marque.unlink()
    cfg.symlink_to("introuvable")
    assert "illisible" in lancer(1)
    assert cfg.is_symlink() and not marque.exists()
    cfg.unlink()
    marque.symlink_to("introuvable")
    assert "demarrage.json" in lancer(1)
    assert marque.is_symlink() and not cfg.exists()
    marque.unlink()

    lancer(servi)
    assert cfg.read_bytes() == contenu.replace(b"[::1]:23456", b"0.0.0.0:8080")
    lancer(0, "--check")

    cfg.unlink()
    marque.unlink()
    message = "Ajoutez le récepteur dans Réglages › Station"
    assert lancer(2, "--add-receiver").strip() == message
    assert not list(cfg.parent.iterdir())
    assert message in lancer(servi, STATION_ADD_RECEIVER="1")
    assert cfg.exists() and marque.exists()

#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Construit la Station et vérifie son premier démarrage sans partager de périphérique."""
import json
from pathlib import Path
import re
import subprocess
import sys
import time

RACINE = Path(__file__).resolve().parents[3]
COMPOSE = RACINE / "deploy/station/docker-compose.yml"
RECETTE = "deploy/docker/station.Dockerfile"


def docker(*args, delai=60):
    return subprocess.check_output(
        ["docker", *args], cwd=RACINE, text=True, timeout=delai
    ).strip()


def verifier(condition, message):
    if not condition:
        raise SystemExit(message)


def journaux(cid):
    try:
        sortie = subprocess.check_output(
            ["docker", "logs", cid], stderr=subprocess.STDOUT, timeout=15
        ).decode("utf-8", errors="replace")
    except (OSError, subprocess.SubprocessError) as erreur:
        print(f"Journaux indisponibles ({erreur})", file=sys.stderr)
        return
    # Le lanceur écrit le code de l’assistant sur la sortie d’erreur.
    print(re.sub(r"(?im)(\bcode\s+)[^\r\n]+", r"\1[masqué]", sortie), file=sys.stderr)


def sonder(cid, sonde, route):
    limite = time.monotonic() + 30
    while True:
        try:
            reponse = subprocess.run(
                ["docker", "exec", cid, "bash", "-ec", sonde, "sonde", route],
                capture_output=True, timeout=10,
            )
            if reponse.returncode == 0:
                entete, _, corps = reponse.stdout.partition(b"\r\n\r\n")
                if route == "/":
                    if (entete.startswith(b"HTTP/1.1 302 ") and
                            b"location: /vigie/mise-en-route.html" in entete.lower()):
                        return
                elif entete.startswith(b"HTTP/1.1 200 ") and corps:
                    if route in ("/health", "/api/status"):
                        if isinstance(json.loads(corps), dict):
                            return
                    elif not route.endswith(".html") or b"mise-en-route.js" in corps:
                        return
        except (subprocess.TimeoutExpired, ValueError):
            pass
        if time.monotonic() >= limite:
            raise SystemExit(f"Station inaccessible ou réponse invalide sur {route}")
        time.sleep(0.5)


def essai():
    # Lire la configuration uniquement. Ne jamais démarrer le service qui déclare un port série.
    config = json.loads(docker("compose", "-f", str(COMPOSE), "config", "--format", "json"))
    build = config["services"]["station"]["build"]
    verifier(Path(build["context"]).resolve() == RACINE and build["dockerfile"] == RECETTE,
             "Le contexte ou le Dockerfile de Compose ne correspond pas au dépôt Station.")
    verifier("target" not in build and "RTKC_STATION_TARGET" not in COMPOSE.read_text(encoding="utf-8"),
             "La Station doit se construire sans sélection d’édition.")

    image = docker("build", "--quiet", "-f", RECETTE, ".", delai=3600)
    # Ni port publié, ni dossier de l’hôte, ni secrets. Les données disparaissent à l’arrêt.
    cid = docker("run", "-d", "--network=none", "--read-only", "--cap-drop=ALL",
                 "--security-opt=no-new-privileges", "--tmpfs", "/etc/rtkc-station:uid=10002,mode=0700",
                 "--tmpfs", "/var/lib/rtkc-station:uid=10002,mode=0700", image)
    try:
        version = docker("exec", cid, "sh", "-ec",
                         'test "$(id -u)" = 10002 && ! command -v cargo && ! command -v rustc '
                         '&& /usr/local/bin/rtkc-station --version')
        groupes = docker("exec", cid, "id", "-nG").split()
        verifier("dialout" in groupes, "Groupe dialout absent.")
        attendue = (RACINE / "c_port/station/VERSION").read_text(encoding="utf-8").strip()
        verifier(version == f"RTKC Station {attendue}", f"Version attendue {attendue}, obtenu {version}")
        # Bash est déjà requis par le lanceur. Aucun client HTTP ajouté à l'image.
        sonde = r"""
            exec 3<>/dev/tcp/127.0.0.1/8080
            printf 'GET %s HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nConnection: close\r\n\r\n' "$1" >&3
            cat <&3
        """
        for route in ("/", "/health", "/api/status", "/vigie/mise-en-route.html",
                      "/vigie/vigie.css", "/vigie/affichage.js", "/vigie/gabarits.js",
                      "/vigie/pages.js", "/vigie/composants.js", "/vigie/mise-en-route.js"):
            sonder(cid, sonde, route)
        print(version, "— UID 10002, groupe dialout, premier démarrage et assistant vérifiés")
    except (Exception, SystemExit):
        journaux(cid)
        raise
    finally:
        docker("rm", "-f", cid)


if __name__ == "__main__":
    essai()

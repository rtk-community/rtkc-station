# SPDX-License-Identifier: AGPL-3.0-or-later
"""Ports de la boucle locale des bancs isolés dans leur espace réseau."""
import socket
import sys
from pathlib import Path

_candidats = iter(range(20000, 30000))


def port_libre():
    for port in _candidats:
        with socket.socket() as tcp, socket.socket(type=socket.SOCK_DGRAM) as udp:
            try:
                tcp.bind(("127.0.0.1", port))
                udp.bind(("127.0.0.1", port))
            except OSError:
                continue
            return port
    raise RuntimeError("Plus de port libre pour le banc")


def diagnostic(nom):
    print(f"Écart du scénario {nom}, ports TCP du banc", file=sys.stderr)
    try:
        print(Path("/proc/net/tcp").read_text(encoding="ascii"), file=sys.stderr)
    except OSError as erreur:
        print(erreur, file=sys.stderr)

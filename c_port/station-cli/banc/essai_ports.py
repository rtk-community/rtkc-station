# SPDX-License-Identifier: AGPL-3.0-or-later
"""Un port occupé en TCP ou seulement en UDP est exclu. La fermeture ne le recycle pas."""
from pathlib import Path
import runpy
import socket

port_libre = runpy.run_path(str(Path(__file__).with_name("ports.py")))["port_libre"]
with socket.socket() as tcp, socket.socket(type=socket.SOCK_DGRAM) as udp:
    tcp.bind(("127.0.0.1", 20000))
    udp.bind(("127.0.0.1", 20001))
    premier = port_libre()
    assert 20002 <= premier < 30000
assert premier < port_libre() < 30000
print("Ports de l’essai distincts, occupations TCP et UDP respectées")

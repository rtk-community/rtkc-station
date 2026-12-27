# SPDX-License-Identifier: AGPL-3.0-or-later
"""Démarrage normal sur deux entrées fictives, sans matériel."""
from http.client import HTTPConnection
import json
import os
from pathlib import Path
import selectors
import subprocess
import sys
import tempfile
import time

program = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as work:
    config = Path(work)/"station.toml"
    port = Path(work)/"port-absent"
    config.write_text('version = 1\n[station]\nname = "Base"\n[api]\nlisten = "127.0.0.1:22763"\n' +
                      "".join(f'[[pipeline]]\nid = "{name}"\n[[pipeline.input]]\nkind = "serial"\n'
                              f'device = "{port}"\nbaud = 115200\n' for name in ("r1", "r2")))
    with subprocess.Popen([program, "--config", config], cwd=work, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, env=dict(os.environ, STATION_BASE_DIR=work)) as child:
        log = b""
        try:
            with selectors.DefaultSelector() as selector:
                selector.register(child.stdout, selectors.EVENT_READ)
                end = time.monotonic() + 20
                while b"interface sur http://127.0.0.1:22763" not in log:
                    assert selector.select(max(0, end-time.monotonic())), log
                    block = os.read(child.stdout.fileno(), 8192)
                    assert block, log
                    log += block
                assert "WARN chaîne r1, port série déjà utilisé par r2".encode() in log, log
                assert child.poll() is None
                http = HTTPConnection("127.0.0.1", 22763, timeout=5)
                try:
                    for text, llh in [
                        ("Latitude: 48.5\nLongitude: 2° 15' 00.0\" Ouest\nHELL: 100", [48.5, -2.25, 100]),
                        ("Lat: 33° 30' South\nLon: 70° 15' West\nHELL: 10", [-33.5, -70.25, 10]),
                    ]:
                        http.request("POST", "/api/position/parse", json.dumps({"text": text}),
                                     {"Content-Type": "application/json", "Origin": "http://127.0.0.1:22763"})
                        response = http.getresponse()
                        body = response.read()
                        assert response.status == 200 and json.loads(body)["llh"] == llh, body
                finally:
                    http.close()
        finally:
            child.terminate()
            try:
                child.wait(timeout=10)
            except subprocess.TimeoutExpired:
                child.kill()
                raise
print("Doublon signalé, démarrage maintenu, deux positions vérifiées par l’API")

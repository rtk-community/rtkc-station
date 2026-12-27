# SPDX-License-Identifier: AGPL-3.0-or-later
"""Vérification de la télémétrie C, uniquement dans un espace réseau limité à lo."""
import json
from pathlib import Path
import socket
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import hub


def main(binaire):
    if {n for _, n in socket.if_nameindex()} != {'lo'}:
        raise SystemExit('boucle locale seule requise')
    url = 'http://127.0.0.1:{h}'
    config = 'url = "' + url + '"\ntoken_file = "secrets/hub"\ntelemetry = true\nupdate = false\n'
    route = '/api/v1/station/telemetry'
    scripts = dict(hub.NORMAL)
    scripts[route] = [hub.jrep(429, {'code': 'quota', 'error': 'test', 'retryable': True,
                                     'retry_after_s': 1}), hub.jrep(202, {'accepted': True})]
    with tempfile.TemporaryDirectory() as dossier:
        hub.RACINE = dossier
        hub.PKI.update(ac='', autre='')
        stations = []
        try:
            for mode in ('accord', 'absent', 'autre'):
                faux = hub.FauxHub(scripts if mode == 'accord' else hub.NORMAL)
                choix = {'accord': url.format(h=faux.port), 'absent': '', 'autre': url.format(h=1)}
                stations.append(hub.Station(mode, binaire, [], config, faux, {},
                                            {'STATION_DIAGNOSTIC_HUB': choix[mode]}))
            fin = time.monotonic() + 105
            for i, st in enumerate(stations):
                while len(st.faux.recu.get(route, [])) < (2 if i == 0 else 1):
                    if time.monotonic() >= fin or st.proc.poll() is not None:
                        raise RuntimeError('télémétrie absente')
                    time.sleep(.2)
                docs = [json.loads(v.partition(b'\r\n\r\n')[2])['services'] for v in st.faux.recu[route]]
                if i:
                    assert set(docs[0]) == {'rtkc_station', 'edition'}
                else:
                    a, b = docs[:2]
                    assert a['telemetry_4xx'] == 0 and b['telemetry_4xx'] == b['telemetry_errors'] == 1
                    assert b['resumed_calls'] >= 1 and 0 <= b['disk_used_pct'] <= 100
                    assert set(b) == {'rtkc_station', 'edition', 'telemetry_4xx', 'telemetry_errors',
                                      'resumed_calls', 'reports_dropped', 'disk_used_pct'}
                print(('accord et reprise après 429', 'désactivé', 'autre Hub')[i], 'OK')
        finally:
            for st in stations:
                st.arret()


if __name__ == '__main__':
    main(str(Path(sys.argv[1]).resolve()))

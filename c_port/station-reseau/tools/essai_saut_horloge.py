"""Essai de bout en bout du saut d'horloge (C seulement) : la vraie Station C, un faux récepteur
RTCM (station-paquet/banc/faux_recepteur.c) sur 127.0.0.1, et l'heure murale de la Station seule
avancée d'un coup de 69 min pendant qu'elle tourne (libfaketime, horloge monotone laissée vraie :
DONT_FAKE_MONOTONIC=1). C'est ce que fait chrony quand il remet à l'heure une Station sur Raspberry
Pi sans pile d'horloge, repartie après une coupure de courant de la dernière heure sauvegardée.

Attendu :
  - le saut est consigné « heure corrigée de +4140 s » (événement clock_step de /api/monitor) ;
  - il n'est compté ni comme coupure (/api/flux/coupures), ni dans les secondes sans réception
    du jour (/api/flux/disponibilite) : le flux n'a pas cessé ;
  - avant le saut, aucun événement d'horloge.
Avant la correction, la Station comptait une coupure de 4 140 s et ne disait rien du saut.

Usage : python3 -I essai_saut_horloge.py --station <rtkc-station> --faux-recepteur <faux_recepteur>
        [--libfaketime /usr/lib/x86_64-linux-gnu/faketime/libfaketime.so.1]
Aucune machine réelle : tout tourne sur 127.0.0.1, dans un dossier temporaire effacé à la fin."""
import argparse
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.request
from pathlib import Path

SAUT_S = 69 * 60
ECHECS = []


def ok(cond, quoi):
    print(('ok    ' if cond else 'ÉCHEC ') + quoi)
    if not cond:
        ECHECS.append(quoi)


def port_libre():
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        return s.getsockname()[1]


def lire(url):
    with urllib.request.urlopen(url, timeout=10) as r:
        return json.loads(r.read())


def durees(o, cle='s'):
    """Toutes les valeurs numériques de la clé `cle` dans un document JSON."""
    if isinstance(o, dict):
        for k, v in o.items():
            if k == cle and isinstance(v, (int, float)):
                yield v
            else:
                yield from durees(v, cle)
    elif isinstance(o, list):
        for v in o:
            yield from durees(v, cle)


def evenements_horloge(url):
    return [e for e in lire(url + '/api/monitor').get('events', []) if e.get('key') == 'horloge']


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--station', required=True)
    a.add_argument('--faux-recepteur', required=True)
    a.add_argument('--libfaketime', default='/usr/lib/x86_64-linux-gnu/faketime/libfaketime.so.1')
    o = a.parse_args()
    if not os.path.exists(o.libfaketime):
        print('libfaketime absente (paquet faketime) : essai impossible')
        return 2
    d = Path(tempfile.mkdtemp(prefix='essai-saut-horloge-'))
    port, pr = port_libre(), port_libre()
    url = f'http://127.0.0.1:{port}'
    (d / 'station.toml').write_text('\n'.join([
        '[station]', 'name = "Essai saut d\'horloge"', '', '[api]', f'listen = "127.0.0.1:{port}"', '',
        '[[pipeline]]', 'id = "toit"', '[[pipeline.input]]', 'kind = "tcp"', f'address = "127.0.0.1:{pr}"', '']))
    decalage = d / 'decalage'
    decalage.write_text('+0\n')
    env = dict(os.environ, LD_PRELOAD=o.libfaketime, FAKETIME_TIMESTAMP_FILE=str(decalage), FAKETIME_NO_CACHE='1',
               DONT_FAKE_MONOTONIC='1', ST_HORLOGE_ETAT='synchro')
    faux = subprocess.Popen([os.path.abspath(o.faux_recepteur), 'rtcm', '12471', str(pr)],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    journal = open(d / 'station.log', 'wb')
    st = subprocess.Popen([os.path.abspath(o.station), '--config', str(d / 'station.toml')], cwd=d, env=env,
                          stdout=journal, stderr=subprocess.STDOUT)
    try:
        for _ in range(150):
            try:
                s = lire(url + '/api/status')
                if s['pipelines'] and s['pipelines'][0]['inputs'][0]['state'] == 'receiving':
                    break
            except OSError:
                pass
            time.sleep(0.2)
        else:
            ok(False, 'la Station reçoit le faux récepteur : ' + (d / 'station.log').read_text(errors='replace')[-1500:])
            return 1
        # Trois relevés Vigie et surveillance (10 s chacun) à l'heure vraie.
        time.sleep(32)
        ok(not evenements_horloge(url), 'avant le saut : aucun événement d\'horloge')
        coup = lire(url + '/api/flux/coupures?days=1')
        ok(max(durees(coup), default=0) < 60, f'avant le saut : aucune coupure ({json.dumps(coup)[:300]})')
        t0 = time.time()
        decalage.write_text(f'+{SAUT_S}\n')
        time.sleep(35)
        # Latence (heure de la Station - heure GNSS des trames du faux récepteur, resté à l'heure vraie).
        lat = [p.get('latency_ms') for p in lire(url + '/api/monitor').get('pipelines', [])]
        ok(lat and lat[0] is not None and abs(lat[0] / 1000 - SAUT_S) < 60,
           f'la Station voit son heure avancée de 69 min (latence {lat})')
        ev = evenements_horloge(url)
        ok(any(e.get('event') == 'clock_step' and f'+{SAUT_S} s' in e.get('message', '') for e in ev),
           f'saut consigné « heure corrigée de +{SAUT_S} s » ({json.dumps(ev, ensure_ascii=False)[:400]})')
        coup = lire(url + '/api/flux/coupures?days=1')
        ok(max(durees(coup), default=0) < 60,
           f'le saut n\'est pas compté comme coupure ({json.dumps(coup, ensure_ascii=False)[:400]})')
        dispo = lire(url + '/api/flux/disponibilite?days=1')
        ok(max(durees(dispo, 'down_s'), default=0) < 60,
           f'aucune seconde sans réception due au saut ({json.dumps(dispo, ensure_ascii=False)[:400]})')
        ok(min(durees(dispo, 'availability_pct'), default=0) >= 50,
           'disponibilité du jour comptée sur la durée vraie des relevés, pas sur le saut (premier relevé '
           'sans base de comparaison : moins de 100 % sur un essai court)')
        ok(st.poll() is None, f'la Station tourne toujours ({time.time() - t0:.0f} s après le saut)')
    finally:
        for p in (st, faux):
            if p.poll() is None:
                p.terminate()
                try:
                    p.wait(10)
                except subprocess.TimeoutExpired:
                    p.kill()
        journal.close()
        if ECHECS:
            print('journal de la Station :', (d / 'station.log').read_text(errors='replace')[-1500:])
        shutil.rmtree(d, ignore_errors=True)
    print(f'{len(ECHECS)} échec(s)')
    return 1 if ECHECS else 0


if __name__ == '__main__':
    sys.exit(main())

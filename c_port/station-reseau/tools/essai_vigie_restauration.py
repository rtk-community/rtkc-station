#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""« Garder mes réglages » et « Restaurer mes réglages » dans Chromium, contre la vraie Station C sur
127.0.0.1 (scripts/test-station-vigie-restauration.cjs) : téléchargement avec et sans mots de passe, aperçus
sans effet, restauration en service ; puis deux Stations neuves, l'une avec ce fichier, l'autre avec un
settings.conf de RTKBase, jusqu'à la page ouverte. La Station est relancée quand elle s'arrête, comme par
son service. Données inventées ; rien n'écoute aux adresses des casters ; aucun récepteur.

Usage : essai_vigie_restauration.py --station BIN
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ICI = Path(__file__).resolve().parent
RACINE = ICI.parents[2]
OUTILS = __import__('runpy').run_path(str(ICI / 'essai_vigie_sans_maquette.py'))
port_libre, requete, environ = OUTILS['port_libre'], OUTILS['requete'], OUTILS['environ']
SECRET = 'source-factice-essai'

RTKBASE = '''[general]
BASENAME=ferme
[main]
position='46.500000000 2.500000000 210.0000'
com_port='ttyESSAI0'
com_port_settings='115200:8:n:1'
receiver='U-blox_ZED-F9P'
receiver_format='ubx'
antenna_info='ADVNULLANTENNA'
[ntrip_A]
svr_addr_a='127.0.0.1'
svr_port_a='PORT'
svr_pwd_a='source-factice-essai'
mnt_name_a='FERME1'
rtcm_msg_a='1005(10),1077'
'''


class Station:
    def __init__(self, racine, nom, binaire, config=None):
        self.d, self.port, self.fini = racine / nom, port_libre(), False
        self.url = f'http://127.0.0.1:{self.port}'
        (self.d / 'secrets').mkdir(parents=True, mode=0o700)
        if config:
            (self.d / 'secrets' / 'ui-password').write_text(OUTILS['empreinte_origine']())
            (self.d / 'secrets' / 'source').write_text(SECRET + '\n')
            for f in (self.d / 'secrets').iterdir():
                f.chmod(0o600)
            (self.d / 'station.toml').write_text(config + f'[api]\nlisten = "127.0.0.1:{self.port}"\n')
        self.journal = open(racine / (nom + '.log'), 'wb')
        self.binaire, self.p = binaire, None
        self.lancer()
        threading.Thread(target=self.veiller, daemon=True).start()
        for _ in range(150):
            try:
                if requete(self.url + '/api/status')[0] == 200:
                    return
            except OSError:
                time.sleep(0.2)
        raise SystemExit('la Station ne répond pas : ' + (racine / (nom + '.log')).read_text(errors='replace')[-2000:])

    def lancer(self):
        e = environ(self.d)
        e['STATION_LISTEN'] = f'127.0.0.1:{self.port}'
        e['STATION_SYS_DIR'] = str(self.d / 'sans-materiel')  # la liste des ports ne dépend pas de la machine d'essai
        self.p = subprocess.Popen([self.binaire, '--config', str(self.d / 'station.toml')], cwd=self.d, env=e, stdout=self.journal,
                                  stderr=subprocess.STDOUT)

    def veiller(self):
        while not self.fini:
            if self.p.poll() is not None:
                time.sleep(1)
                if not self.fini:
                    self.lancer()
            time.sleep(0.2)

    def arreter(self):
        self.fini = True
        time.sleep(1.3)
        if self.p.poll() is None:
            self.p.terminate()
            try:
                self.p.wait(10)
            except subprocess.TimeoutExpired:
                self.p.kill()
        self.journal.close()


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--station', required=True)
    binaire = os.path.abspath(a.parse_args().station)
    racine = Path(tempfile.mkdtemp(prefix='essai-vigie-restauration-'))
    fichiers = racine / 'fichiers'
    fichiers.mkdir()
    muet = port_libre()
    (fichiers / 'settings.conf').write_text(RTKBASE.replace('PORT', str(muet)))
    config = f'''[station]
name = "Base du Verger"
[[pipeline]]
id = "base"
[pipeline.station]
station_id = 12
llh = [46.500000000, 2.500000000, 210.0000]
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:{port_libre()}"
[[pipeline.output]]
kind = "ntrip"
host = "127.0.0.1"
port = {muet}
mountpoint = "VERGER1"
password_file = "secrets/source"
'''
    bon = True
    try:
        for nom, conf, plus in (('service', config, []), ('neuve-station', None, ['--neuve', '--neuve-fichier', 'station.json', '--nom', 'Base du Verger']),
                                ('neuve-rtkbase', None, ['--neuve', '--neuve-fichier', 'settings.conf', '--nom', 'FERME1'])):
            st = Station(racine, nom, binaire, conf)
            try:
                r = subprocess.run(['node', str(RACINE / 'scripts' / 'test-station-vigie-restauration.cjs'), '--station', st.url, '--mdp', 'admin',
                                    '--fichiers', str(fichiers), '--dossier', str(st.d), '--secret', SECRET, *plus], cwd=RACINE)
                bon = bon and r.returncode == 0
            finally:
                st.arreter()
    finally:
        shutil.rmtree(racine, ignore_errors=True)
    print('réglages dans un fichier, vraie Station dans Chromium : ' + ('tout est bon' if bon else 'échec'))
    sys.exit(0 if bon else 1)


if __name__ == '__main__':
    main()

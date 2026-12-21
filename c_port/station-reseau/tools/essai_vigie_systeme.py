# SPDX-License-Identifier: AGPL-3.0-or-later
"""Pages « Système » de l'interface Vigie de la Station C, dans Chromium (scripts/test-station-vigie-systeme.cjs).

Appelé par essai_vigie_station.py, une ligne par page. Chaque page est essayée avec deux chaînes,
contre une vraie Station C lancée sur 127.0.0.1 dans un dossier jetable, avec ses faux récepteurs. La Station est « supervisée » comme par son service
système : quand elle s'arrête (redémarrage demandé depuis la page, réglage appliqué, copie remise),
elle est relancée aussitôt. Un mot de passe d'essai est choisi avant l'essai.
Aucune action sur la machine elle-même : le service d'alimentation n'est pas installé (les boutons
« Redémarrer la machine » et « Éteindre » sont éteints, la page le dit), la mise à jour du système
n'est jamais lancée, le fichier de mise à jour envoyé est refusé avant toute écriture.
"""
import json
import subprocess
import threading
import time
from pathlib import Path

MOT_DE_PASSE = 'essai-essai-1234'


class Supervision:
    """Relance la Station quand elle s'arrête, comme le service système (Restart=always)."""

    def __init__(self, st, binaire):
        self.st, self.binaire, self.fin = st, binaire, threading.Event()
        self.relances = 0
        self.fil = threading.Thread(target=self.veiller, daemon=True)
        self.fil.start()

    def veiller(self):
        while not self.fin.wait(0.3):
            p = self.st.proc
            if p is not None and p.poll() is not None and not self.fin.is_set():
                self.relances += 1
                try:
                    self.st.demarrer(self.binaire)
                except BaseException:  # noqa: BLE001 - la page dira que la Station ne revient pas
                    return

    def arreter(self):
        self.fin.set()
        self.fil.join(90)


def page(o, nom, Station, requete, ok, racine):
    """Essaie la page `nom` (sans .html), Station à deux chaînes."""
    chaines = ['toit', 'mat']
    st = Station(o.station, o.faux_recepteur, chaines)
    sup = None
    try:
        # Un jour ancien dans les enregistrements de « toit » (pour « Faire de la place »), puis le
        # mot de passe d'essai.
        vieux = Path(st.dir) / 'archives-toit' / '20200101'
        vieux.mkdir(parents=True, exist_ok=True)
        (vieux / '00.rtcm3').write_bytes(b'\xd3' * 1000)
        s, _, _ = requete(st.url + '/api/login/setup', 'POST', json.dumps({'password': MOT_DE_PASSE}).encode())
        ok(s == 200, f'{nom} : mot de passe d\'essai choisi')
        sup = Supervision(st, o.station)
        r = subprocess.run(['node', str(Path(racine) / 'scripts' / 'test-station-vigie-systeme.cjs'), '--station', st.url,
                            '--page', nom, '--mot-de-passe', MOT_DE_PASSE], cwd=racine)
        ok(r.returncode == 0, f'page {nom} dans Chromium')
    finally:
        if sup:
            sup.arreter()
        # La Station a pu être relancée à l'instant : on lui laisse le temps de répondre.
        time.sleep(0.2)
        st.arreter()

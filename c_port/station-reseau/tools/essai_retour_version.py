#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
"""Retour à la version publiée 1.0.0-rc.2 sans perdre de réglage : les deux vrais programmes se
relaient dans le même dossier, sur 127.0.0.1 seulement.

1. La version publiée crée le mot de passe et enregistre des réglages de la page.
2. La nouvelle version les garde, ainsi que la session ouverte, puis change un libellé, les deux
   réglages qu'elle ajoute, le nom de la base (station.toml), un réglage OSNMA, et ouvre l'accès local
   sans mot de passe.
3. La version publiée revient : tous ses réglages, la session, le mot de passe et le nom sont là. Elle
   change la commune.
4. La nouvelle version revient : la commune et les réglages ajoutés sont là.
5. Un vigie.json laissé par une version de développement, avec les réglages ajoutés dedans, est rangé
   au premier démarrage, sans aucun geste : la version publiée le relit.
6. Une clé inconnue n'efface plus les autres réglages, et un fichier illisible est gardé à côté.

Usage : unshare -rn python3 -I station-miseenroute/banc/sans-reseau python3 -I
        station-reseau/tools/essai_retour_version.py --station NOUVEAU --publiee ANCIEN
ANCIEN est le programme du paquet publié (rtkc-station-c-1.0.0-rc.2-…). Dossier temporaire effacé à la
fin ; aucune machine réelle."""
import argparse
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

MOT_DE_PASSE = 'essai-retour-1234'
AJOUTES = {'hub_read', 'update_check_daily', 'enregistrements_plein', 'enregistrements_max_pct'}
ECHECS = []


def ok(cond, quoi, detail=''):
    print(('ok    ' if cond else 'ÉCHEC ') + quoi + ('' if cond or not detail else f' : {detail}'), flush=True)
    if not cond:
        ECHECS.append(quoi)


def port_libre():
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        return s.getsockname()[1]


class Station:
    """Un programme lancé sur le dossier commun ; arrêté proprement à la sortie du bloc."""

    port = port_libre()  # le même pour les deux programmes : il est écrit dans station.toml

    def __init__(self, dossier, programme, cookie=''):
        self.d, self.programme, self.cookie = dossier, os.path.abspath(programme), cookie
        self.url = f'http://127.0.0.1:{self.port}'
        self.journal = dossier.parent / 'journal.txt'

    def __enter__(self):
        env = {k: v for k, v in os.environ.items() if not k.startswith('STATION_')}
        env['STATION_SYS_DIR'] = str(self.d.parent / 'sans-materiel')
        with open(self.journal, 'wb') as f:
            self.p = subprocess.Popen([self.programme, '--config', str(self.d / 'station.toml')], cwd=self.d, env=env,
                                      stdout=f, stderr=subprocess.STDOUT)
        for _ in range(150):
            try:
                if self.req('GET', '/api/login')[0] == 200:
                    return self
            except OSError:
                pass
            if self.p.poll() is not None:
                break
            time.sleep(0.2)
        texte = self.lire_journal()[-2000:]
        self.__exit__()
        raise SystemExit('la Station ne répond pas : ' + texte)

    def __exit__(self, erreur=None, *_):
        tournait = self.p.poll() is None
        if tournait:
            self.p.terminate()
            try:
                self.p.wait(20)
            except subprocess.TimeoutExpired:
                self.p.kill()
                self.p.wait()
        if not erreur and (not tournait or self.p.returncode):
            ok(False, 'la Station tourne jusqu\'au bout et s\'arrête sans erreur', (self.p.returncode, self.lire_journal()[-2000:]))

    def lire_journal(self):
        return self.journal.read_text(errors='replace')

    def req(self, methode, chemin, corps=None):
        h = {'Content-Type': 'application/json', 'Origin': self.url}
        if self.cookie:
            h['Cookie'] = self.cookie
        r = urllib.request.Request(self.url + chemin, method=methode, headers=h,
                                   data=None if corps is None else json.dumps(corps).encode())
        try:
            with urllib.request.urlopen(r, timeout=20) as x:
                biscuit = x.headers.get('Set-Cookie')
                if biscuit:
                    self.cookie = biscuit.split(';')[0]
                return x.status, json.loads(x.read() or b'null')
        except urllib.error.HTTPError as e:
            return e.code, e.read().decode(errors='replace')

    def reglages(self):
        return self.req('GET', '/api/vigie/settings')[1]

    def regler(self, **k):
        s, v = self.req('POST', '/api/vigie/settings', k)
        ok(s == 200, f'réglage accepté : {", ".join(k)}', v)


def ecarts(vu, voulu):
    return {k: (vu.get(k), v) for k, v in voulu.items() if vu.get(k) != v}


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--station', required=True)
    a.add_argument('--publiee', required=True)
    o = a.parse_args()
    for nom, p in (('nouvelle', o.station), ('publiée', o.publiee)):
        print(f'version {nom} :', subprocess.run([p, '--version'], capture_output=True, text=True).stdout.strip())
    racine = Path(tempfile.mkdtemp(prefix='essai-retour-version-'))
    try:
        d = racine / 'station'
        d.mkdir()
        toml, vigie, ajouts = d / 'station.toml', d / 'vigie.json', d / 'vigie-ajouts.json'
        toml.write_text(f'[station]\nname = "Base Essai"\n[api]\nlisten = "127.0.0.1:{Station.port}"\n'
                        f'[[pipeline]]\nid = "base"\n[[pipeline.input]]\nkind = "tcp"\naddress = "127.0.0.1:{port_libre()}"\n')
        voulu = {'code': 'ESSA', 'labels': {'base': 'Toit nord'}, 'pays': 'France', 'duree_jours': 100, 'maj_auto': 'toutes',
                 'maj_creneau': '03:00', 'maj_canal': 'essai', 'journaux_jours': 30, 'age_max_s': 8, 'historiques': False}

        print('-- 1. version publiée')
        with Station(d, o.publiee) as s:
            ok(s.req('POST', '/api/login/setup', {'password': MOT_DE_PASSE})[0] == 200, 'mot de passe créé')
            s.regler(**voulu)
            session = s.cookie

        print('-- 2. nouvelle version')
        ajoutes = {'update_check_daily': False, 'hub_read': {'hub-essai': 7}, 'enregistrements_plein': 'effacer',
                   'enregistrements_max_pct': 80}
        with Station(d, o.station, session) as s:
            e = ecarts(s.reglages(), voulu)
            ok(not e, 'les réglages de la version publiée sont gardés', e)
            ok(s.req('GET', '/api/login')[1].get('logged_in') is True, 'la session ouverte avant la mise à jour sert encore')
            voulu['labels'] = {'base': 'Toit sud'}
            s.regler(labels=voulu['labels'])
            s.regler(**ajoutes)
            r = s.req('POST', '/api/login/local', {'required': False})
            ok(r[0] == 200, 'accès local sans mot de passe enregistré', r)
            r = s.req('POST', '/api/settings/apply', {'change': {'op': 'station_name', 'name': 'Base Essai Deux'}})
            ok(r[0] in (200, 202), 'nom de la base changé dans station.toml', r)
            osnma = s.req('GET', '/api/osnma/settings')[1]
            osnma = s.req('POST', '/api/osnma/settings', {'actif': not osnma['actif']})
            ok(osnma[0] == 200, 'réglage OSNMA changé', osnma)
        cles = set(json.loads(vigie.read_text()))
        ok(not cles & AJOUTES, 'vigie.json ne porte aucune clé que la version publiée ignore', sorted(cles & AJOUTES))

        print('-- 3. retour à la version publiée')
        r = subprocess.run([o.publiee, '--config', str(toml), '--check'], capture_output=True, text=True)
        ok(r.returncode == 0, 'station.toml accepté par la version publiée (--check)', r.stdout + r.stderr)
        with Station(d, o.publiee, session) as s:
            e = ecarts(s.reglages(), voulu)
            ok(not e, 'tous les réglages de la page sont gardés', e)
            ok(s.req('GET', '/api/login')[1].get('logged_in') is True, 'la session sert encore')
            ok(s.req('GET', '/api/config')[1].get('station', {}).get('name') == 'Base Essai Deux', 'le nom changé entre-temps est gardé')
            r = s.req('GET', '/api/osnma/settings')
            ok(r == osnma, 'le réglage OSNMA est gardé', (r, osnma))
            ok('réglage inconnu' not in s.lire_journal(), 'rien n\'est refusé au journal', s.lire_journal()[-600:])
            voulu['commune'] = 'Essai'
            s.regler(commune='Essai')
        with Station(d, o.publiee) as s:
            ok(s.req('POST', '/api/login', {'password': MOT_DE_PASSE})[0] == 200, 'le mot de passe sert encore')
            ok(not ecarts(s.reglages(), voulu), 'réglages encore là après un enregistrement par la version publiée')

        print('-- 4. de nouveau la nouvelle version')
        with Station(d, o.station, session) as s:
            e = ecarts(s.reglages(), voulu | ajoutes)
            ok(not e, 'réglages changés par la version publiée et réglages ajoutés gardés', e)

        print('-- 5. vigie.json d\'une version de développement')
        ajouts.unlink(missing_ok=True)
        dev = voulu | {'update_check_daily': False, 'hub_read': {'hub-essai': 9}, 'maj_accord': None, 'journal_acces': False,
                       'recepteurs_experimentaux': False}
        vigie.write_text(json.dumps(dev))
        with Station(d, o.station, session) as s:
            e = ecarts(s.reglages(), dev)
            ok(not e, 'tout est repris', e)
        with Station(d, o.publiee, session) as s:
            e = ecarts(s.reglages(), voulu)
            ok(not e, 'la version publiée relit tout, sans réglage enregistré entre-temps', e)

        print('-- 6. clé inconnue, fichier illisible')
        vigie.write_text(json.dumps(voulu | {'reglage_futur': [1, 2]}))
        with Station(d, o.station, session) as s:
            e = ecarts(s.reglages(), voulu)
            ok(not e, 'une clé inconnue n\'efface aucun réglage', e)
            ok('« reglage_futur »' in s.lire_journal(), 'elle est signalée au journal', s.lire_journal()[-600:])
            ok(s.req('POST', '/api/vigie/settings', {'reglage_futur': 1})[0] == 422, 'l\'API la refuse toujours')
            s.regler(commune='Essai')
        garde = json.loads(ajouts.read_text()) if ajouts.exists() else {}
        ok(garde.get('reglage_futur') == [1, 2], 'elle est gardée dans vigie-ajouts.json', garde)
        casse = '{"code":"ESSA",'
        vigie.write_text(casse)
        with Station(d, o.station, session) as s:
            ok('vigie.json : JSON illisible' in s.lire_journal(), 'fichier illisible signalé au journal', s.lire_journal()[-600:])
            s.regler(commune='Essai')
            s.regler(commune='Essai')
        cote = [p.read_text() for p in d.glob('vigie-mis-de-cote-*.json')]
        ok(cote == [casse], 'le fichier illisible est gardé tel quel, une seule fois', cote)
    finally:
        shutil.rmtree(racine, ignore_errors=True)
    print(f'{len(ECHECS)} échec(s)')
    return 1 if ECHECS else 0


if __name__ == '__main__':
    sys.exit(main())

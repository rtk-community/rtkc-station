#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Place des enregistrements, avec la vraie Station C sur un petit disque en mémoire.

    unshare -rnm … python3 -I place.py --station <rtkc-station> --faux-recepteur <faux_recepteur>

Le disque porte les réglages, les journaux et les enregistrements. Une Station mise à jour, sans aucun choix fait,
le trouve rempli à 96 %, puis 97,5 %, puis jusqu'au dernier octet : aucun jour n'est effacé avant sa durée de
conservation, les enregistrements se mettent en pause, la diffusion continue, et ils reprennent seuls.

Puis « effacer les jours les plus anciens » est choisi par l'API : avertissement, rien d'effacé pour rien si la
place est prise par d'autres fichiers, le plus ancien d'abord, un jour jamais envoyé au dépôt en dernier, la veille
gardée. Le disque plein, les enregistrements se mettent en pause ; la place revient : ils reprennent. Puis retour
à la pause : plus rien n'est effacé. Enfin, un enregistrement arrêté par son propriétaire : ses jours restent.

Code de sortie : 0 si tout est conforme, 1 sinon. Durée : quatre minutes environ."""
import argparse
import base64
import datetime
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

HOTE = '127.0.0.1'
MO = 1 << 20
DISQUE = 48 * MO
SANS_PROXY = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def port():
    with socket.socket() as s:
        s.bind((HOTE, 0))
        return s.getsockname()[1]


def attendre(quoi, condition, delai):
    fin = time.monotonic() + delai
    while time.monotonic() < fin:
        try:
            v = condition()
        except OSError:
            v = None
        if v:
            return v
        time.sleep(0.3)
    raise SystemExit(f'ÉCART : {quoi}, pas vu en {delai} s')


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--station', required=True)
    a.add_argument('--faux-recepteur', required=True)
    o = a.parse_args()
    dossier, procs, ecarts = tempfile.mkdtemp(prefix='place-'), [], []
    # Disque propre à cet essai (espace de montage privé) : il disparaît avec lui.
    subprocess.run(['mount', '-t', 'tmpfs', '-o', f'size={DISQUE}', 'tmpfs', dossier], check=True)
    entree, sortie, api = port(), port(), port()
    journal = tempfile.TemporaryFile()

    session = {}

    def lire(chemin):
        with SANS_PROXY.open(urllib.request.Request(f'http://{HOTE}:{api}{chemin}', headers=session), timeout=5) as r:
            return json.load(r)

    def ecrire(chemin, corps, **plus):
        """Code de réponse et en-têtes d'un envoi, comme le fait la page."""
        q = urllib.request.Request(f'http://{HOTE}:{api}{chemin}', json.dumps(corps).encode(),
                                   {'Content-Type': 'application/json', 'Origin': f'http://{HOTE}:{api}', **session, **plus})
        try:
            with SANS_PROXY.open(q, timeout=10) as r:
                return r.status, r.headers
        except urllib.error.HTTPError as e:
            return e.code, e.headers

    def poster(chemin, corps):
        q = urllib.request.Request(f'http://{HOTE}:{api}{chemin}', json.dumps(corps).encode(),
                                   {'Content-Type': 'application/json', 'Origin': f'http://{HOTE}:{api}', **session})
        with SANS_PROXY.open(q, timeout=10) as r:
            return r.read()

    def etat():
        return lire('/api/vigie')['place']

    def alertes():
        return [x for x in lire('/api/monitor')['alerts'] if x['key'] == 'enregistrements']

    def diffuse(duree=4):
        """La sortie TCP donne des trames RTCM pendant toute la durée."""
        with socket.create_connection((HOTE, sortie), 5) as s:
            s.settimeout(5)
            fin, recu = time.monotonic() + duree, 0
            while time.monotonic() < fin:
                b = s.recv(65536)
                if not b:
                    return False
                recu += b.count(0xD3)
            return recu > 0

    def remplir(nom, reste):
        """Fichier étranger à la Station, jusqu'à ne laisser que `reste` octets."""
        with open(os.path.join(dossier, nom), 'wb') as f:
            v = os.statvfs(dossier)
            n = v.f_bavail * v.f_frsize - reste
            try:
                while n > 0:
                    n -= f.write(b'\0' * min(n, MO))
                f.flush()
            except OSError:
                pass

    def lancer():
        p = subprocess.Popen([os.path.abspath(o.station), '--config', chemin], cwd=dossier, stdout=subprocess.DEVNULL,
                             stderr=journal, env=dict(os.environ, ST_HORLOGE_ETAT='synchro',
                                                  STATION_LOCAL_NETWORKS='127.0.0.0/8'))  # le banc tient lieu d'appareil local
        procs.append(p)
        return p

    def controle(vrai, quoi):
        print(('ok    ' if vrai else 'ÉCART ') + quoi)
        if not vrai:
            ecarts.append(quoi)
    try:
        chemin = os.path.join(dossier, 'station.toml')
        with open(chemin, 'w', encoding='utf-8') as f:
            f.write(f'[station]\nname = "essai"\n[api]\nlisten = "{HOTE}:{api}"\n[[pipeline]]\nid = "base"\n'
                    f'[[pipeline.input]]\nkind = "tcp"\naddress = "{HOTE}:{entree}"\n'
                    f'[[pipeline.output]]\nkind = "tcp_server"\nlisten = "{HOTE}:{sortie}"\n'
                    '[[pipeline.output]]\nkind = "file"\ndir = "rtcm"\nkeep_days = 90\n'
                    '[[pipeline.output]]\nkind = "rinex"\ndir = "rinex"\nkeep_days = 90\ninterval_s = 1\npush = "depot:essai"\n')
        os.chmod(chemin, 0o600)
        aujourdhui = datetime.datetime.now(datetime.timezone.utc)

        def jour(n):
            return (aujourdhui - datetime.timedelta(n)).strftime('%Y%m%d')

        def ranger(sortie, n, nom, contenu):
            d = os.path.join(dossier, sortie, jour(n))
            os.makedirs(d, exist_ok=True)
            with open(os.path.join(d, nom), 'wb') as f:
                f.write(contenu)
            return d

        # Réglage d'une Station existante, écrit avant la mise à jour.
        with open(os.path.join(dossier, 'vigie.json'), 'w', encoding='utf-8') as f:
            f.write('{"commune": "Essai"}\n')
        jours = [jour(n) for n in (9, 8, 7, 6)]
        for k, j in enumerate(jours):  # un jour sur deux dans chaque enregistrement
            d = os.path.join(dossier, ('rtcm', 'rinex')[k % 2], j)
            os.makedirs(d)
            with open(os.path.join(d, '00.rtcm3'), 'wb') as f:
                f.write(b'\0' * 2 * MO)
        # Les trois phases de l'avertissement : pas encore donné, puis donné depuis 24 heures de marche.
        petits = []
        for n in range(20, 40):
            j = (datetime.datetime.now(datetime.timezone.utc) - datetime.timedelta(n)).strftime('%Y%m%d')
            petits.append(os.path.join(dossier, 'rtcm', j))
            os.makedirs(petits[-1])
            with open(os.path.join(petits[-1], '00.rtcm3'), 'wb') as f:
                f.write(b'\0' * 24 * 1024)
        veilles = [ranger(x, 1, '00.rtcm3', b'\0' * 1024) for x in ('rtcm', 'rinex')]

        def recepteur():
            procs.append(subprocess.Popen([os.path.abspath(o.faux_recepteur), 'rtcm', '11', str(entree)],
                                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
            return procs[-1]

        # Un jour jamais envoyé au dépôt, plus ancien que les quatre : ses mesures attendent dans un tampon. Trois
        # semaines tout juste : les mesures d'aujourd'hui, datées dans la semaine, tombent ce jour-là.
        r = recepteur()

        def capter():
            with socket.create_connection((HOTE, entree), 5) as s:
                s.settimeout(5)
                b, fin = b'', time.monotonic() + 6
                while time.monotonic() < fin:
                    b += s.recv(65536)
                return b
        mesures = attendre('mesures du faux récepteur', capter, 40)
        r.terminate()
        r.wait(15)
        minuit = aujourdhui.replace(hour=0, minute=0, second=0, microsecond=0) - datetime.timedelta(21)
        attente = ranger('rinex', 21, f'.spool-{int(minuit.timestamp())}.rtcm', mesures)
        ranger('rinex', 21, '01.rtcm3', b'\0' * 2 * MO)

        def perimer():
            """Jours au-delà de la durée de conservation (90 jours), dans chaque enregistrement."""
            return [ranger(x, n, '00.rtcm3', b'\0' * 1024) for x in ('rtcm', 'rinex') for n in (95, 120)]

        def partis(dossiers):
            return not any(os.path.exists(p) for p in dossiers)
        perimes = perimer()
        # Au-delà de cette durée, mais jamais envoyé au dépôt : gardé, et jamais effacé faute de place sans le choix.
        garde = ranger('rinex', 98, f'.spool-{int((minuit - datetime.timedelta(77)).timestamp())}.rtcm', mesures)
        recepteur()

        def restent():
            return [j for k, j in enumerate(jours) if os.path.exists(os.path.join(dossier, ('rtcm', 'rinex')[k % 2], j))]
        def tous():
            return len(restent()) == 4 and all(os.path.isdir(p) for p in [*petits, *veilles, attente])

        def taille():
            t = 0
            for racine, _, noms in os.walk(os.path.join(dossier, 'rtcm')):
                t += sum(os.path.getsize(os.path.join(racine, n)) for n in noms)
            return t

        def averti(vieux=False):
            """Avertissement donné depuis 24 heures de marche pour le choix en vigueur, comme la Station le note
            (st_place.c) ; `vieux` : noté par une version qui ne disait pas pour quel choix."""
            tete = ''
            if not vieux:
                with open(os.path.join(dossier, 'vigie-ajouts.json'), encoding='utf-8') as f:
                    v = json.load(f)
                tete = (f"2 {v['enregistrements_plein']} {v.get('enregistrements_max_pct', 95)} {v['enregistrements_choisi_ms']} "
                        f'{os.statvfs(dossier).f_fsid:x} ')
            for d in ('rtcm', 'rinex'):
                nom = os.path.join(dossier, d, '.avertissement-place')
                if os.path.exists(nom):
                    os.unlink(nom)
                ligne = f'{tete}{os.stat(os.path.join(dossier, d)).st_ino:x}\n' if tete else ''
                with open(nom, 'w', encoding='ascii') as f:
                    f.write(ligne + '.' * 24)

        # ---- Aucun choix fait : pause. Même un avertissement fini depuis longtemps ne fait rien effacer.
        averti(vieux=True)
        remplir('tiers-0', 11 * MO)  # un peu plus que la réserve
        station = lancer()
        attendre('disque bientôt plein', lambda: etat()['etat'] == 'proche', 30)
        e = etat()
        controle(e['prevu'] and e['prevu']['jours'] > 0, 'ce que « effacer » ferait perdre est annoncé')
        remplir('tiers-1', int(DISQUE * 0.038))
        attendre('pause à 96 %', lambda: etat()['etat'] == 'pause', 30)
        e = etat()
        controle(e['choix'] == 'pause' and 95 <= e['pct'] < 97, f'mise à jour, disque à 96 % : enregistrements en pause ({e["pct"]:.1f} %)')
        controle(lire('/api/vigie/settings')['enregistrements_plein'] == 'pause', 'choix d\'origine : pause')
        def pauses():
            """État et motif des enregistrements dans /api/status."""
            return [(s['state'], s['last_error']) for s in lire('/api/status')['pipelines'][0]['outputs'] if s['label'].startswith(('fichiers', 'rinex'))]
        attendre('sorties en pause', lambda: [x[0] for x in pauses()] == ['error'] * 2, 20)
        controle(set(pauses()) == {('error', 'enregistrement en pause : disque presque plein')},
                 f'RTCM brut et RINEX : même état, même motif ({pauses()})')
        a = attendre('alerte de pause', lambda: [x for x in alertes() if x['level'] == 'critical'], 25)
        controle('aucun jour n\'est effacé' in a[0]['message'], 'pause signalée, sans effacement')
        def constats():
            return [(x['class'], x['level'], x['title']) for x in lire('/api/agents')['diagnoses'] if x['family'] in ('place', 'diag.records')]
        attendre('constat de la pause', lambda: constats() == [('place.pause', 'critical', 'Enregistrements en pause : disque presque plein')], 90)
        controle(True, 'pause dans la cloche et à l\'Accueil : un seul constat, nommé')
        attendre('jours au-delà de la durée de conservation effacés', lambda: partis(perimes), 30)
        controle(True, 'pause : la durée de conservation est toujours suivie')
        controle(os.path.isdir(garde), 'pause : un jour périmé jamais envoyé au dépôt est gardé')
        for nom, reste, quoi in (('tiers-2', int(DISQUE * 0.025), '97,5 %'), ('tiers-3', 0, 'disque rempli jusqu\'au dernier octet')):
            remplir(nom, reste)
            attendre(quoi, lambda: etat()['pct'] >= 97.4, 25)
            avant = taille()
            controle(diffuse(12), f'{quoi} : la diffusion continue')
            controle(tous() and not etat()['jours_effaces'] and taille() == avant, f'{quoi} : aucun jour effacé, enregistrements en pause')
        time.sleep(65)  # la purge d'une sortie RINEX passe chaque minute
        controle(os.path.isdir(garde), 'disque plein, choix « pause » : le jour jamais envoyé au dépôt est toujours là')
        shutil.rmtree(garde, ignore_errors=True)
        station.send_signal(signal.SIGTERM)
        controle(station.wait(60) == 0, 'arrêt propre pendant la pause')
        station = lancer()
        controle(bool(attendre('diffusion après redémarrage', diffuse, 40)), 'redémarrage pendant la pause : diffusion')
        time.sleep(12)
        controle(tous(), 'redémarrage pendant la pause : aucun jour effacé')
        for nom in ('tiers-0', 'tiers-1', 'tiers-2', 'tiers-3'):
            os.unlink(os.path.join(dossier, nom))
        attendre('fin de la pause', lambda: etat()['etat'] == 'bien', 25)
        avant = taille()
        controle(bool(attendre('reprise', lambda: taille() > avant, 25)), 'place revenue : les enregistrements reprennent seuls')
        controle(bool(attendre('sorties reprises', lambda: [x[1] for x in pauses()][0] is None and not any('pause' in (x[1] or '') for x in pauses()), 25)),
                 'place revenue : plus aucun motif de pause')
        controle(not alertes() or bool(attendre('fin de l\'alerte', lambda: not alertes(), 40)), 'place revenue : alerte finie')

        # ---- « Effacer » choisi par l'API, avec les mêmes droits que les réglages voisins.
        c, h = ecrire('/api/login/setup', {'password': 'motdepasse-long'})
        controle(c in (200, 204), 'mot de passe de la page créé')
        # « Forwarded » : demande venue par un relais, donc sans la confiance donnée à la machine elle-même.
        c, _ = ecrire('/api/vigie/settings', {'enregistrements_plein': 'effacer'}, Forwarded='for=127.0.0.1')
        controle(c == 401 and etat()['choix'] == 'pause', 'choix refusé sans connexion')
        session['Cookie'] = h['Set-Cookie'].split(';')[0]
        c, _ = ecrire('/api/vigie/settings', {'enregistrements_plein': 'tout'})
        controle(c == 422, 'choix inconnu refusé')
        c, _ = ecrire('/api/vigie/settings', {'enregistrements_plein': 'effacer'})
        controle(c == 200 and lire('/api/vigie/settings')['enregistrements_plein'] == 'effacer', '« effacer » choisi')
        attendre('choix en vigueur', lambda: etat()['choix'] == 'effacer', 25)
        with open(os.path.join(dossier, 'vigie.json'), encoding='utf-8') as f:
            t = f.read()
        controle('enregistrements' not in t and json.loads(t)['commune'] == 'Essai', 'vigie.json : réglages gardés, sans clé nouvelle')
        station.send_signal(signal.SIGTERM)
        controle(station.wait(60) == 0, 'arrêt propre')
        perimes = perimer()
        remplir('autre', MO // 2)
        station = lancer()
        attendre('premier passage', lambda: etat()['etat'] in ('proche', 'pause'), 30)
        controle(bool(attendre('avertissement', alertes, 25)), 'disque déjà rempli : avertissement')
        attendre('avertissement dans la cloche', lambda: any(x[0].startswith('place.') for x in constats()), 90)
        attendre('durée de conservation avec « effacer »', lambda: partis(perimes), 30)
        time.sleep(12)  # un second passage au moins
        controle(tous(), 'rien d\'effacé avant la fin de l\'avertissement')
        station.send_signal(signal.SIGTERM)
        controle(station.wait(60) == 0, 'arrêt propre pendant l\'avertissement')

        # Avertissement de 24 heures donné, puis seuil baissé et Station relancée aussitôt : 24 heures nouvelles. De
        # même après la reprise, par la page, d'un fichier de réglages gardé avec « effacer ».
        os.unlink(os.path.join(dossier, 'autre'))
        remplir('autre', int(DISQUE * 0.34))
        averti()
        station = lancer()
        attendre('Station prête', lambda: lire('/api/vigie/settings'), 30)
        c, _ = ecrire('/api/vigie/settings', {'enregistrements_max_pct': 60})
        station.kill()
        station.wait(15)
        station = lancer()
        attendre('seuil baissé en vigueur', lambda: etat()['seuil'] == 60, 30)
        time.sleep(12)
        controle(c == 200 and tous() and not etat()['jours_effaces'], 'seuil baissé puis redémarrage : rien d\'effacé')
        fichier = base64.b64encode(poster('/api/vigie/restauration/export', {'passwords': False})).decode()
        c, _ = ecrire('/api/vigie/settings', {'enregistrements_max_pct': 95})
        station.send_signal(signal.SIGTERM)
        station.wait(60)
        averti()
        with open(chemin, encoding='utf-8') as f:
            configuration = f.read()
        station = lancer()
        attendre('Station prête', lambda: lire('/api/vigie/settings'), 30)
        vu = json.loads(poster('/api/vigie/restauration/apercu', {'file_b64': fichier}))
        sous = attendre('place connue', lambda: etat()['effacer_sous'], 30)
        vu = json.loads(poster('/api/vigie/restauration/apercu', {'file_b64': fichier}))
        controle([x for x in vu['repris'] if x['code'] == 'place_effacer'] == [{'code': 'place_effacer', 'seuil': 60, 'sous': sous}],
                 'reprise d\'un fichier : « effacer », son seuil et la place libre annoncés')
        poster('/api/vigie/restauration/appliquer', {'file_b64': fichier, 'apercu': vu['apercu'], 'choix': {'envoyer': True}})
        station.wait(60)
        station = lancer()
        attendre('réglages repris en vigueur', lambda: etat()['seuil'] == 60, 30)
        time.sleep(12)
        controle(tous() and not etat()['jours_effaces'], 'fichier de réglages repris : rien d\'effacé')
        c, _ = ecrire('/api/vigie/settings', {'enregistrements_max_pct': 95})
        station.send_signal(signal.SIGTERM)
        controle(c == 200 and station.wait(60) == 0, 'arrêt propre')
        with open(chemin, 'w', encoding='utf-8') as f:
            f.write(configuration)
        os.unlink(os.path.join(dossier, 'autre'))
        remplir('autre', MO // 2)

        # Place prise par d'autres fichiers : les petits jours ne suffiraient pas, ils restent.
        gros = [os.path.join(dossier, ('rtcm', 'rinex')[k % 2], j) for k, j in enumerate(jours)] + [attente]
        for p in gros:
            os.rename(p, os.path.join(dossier, 'cote-' + os.path.basename(p)))
        averti()
        station = lancer()
        attendre('place prise par d\'autres fichiers', lambda: etat()['etat'] in ('rempli', 'pause'), 30)
        time.sleep(12)
        controle(all(os.path.isdir(p) for p in petits), 'place prise par d\'autres fichiers : aucun ancien jour effacé')
        controle(diffuse(), 'diffusion pendant ce temps')
        station.send_signal(signal.SIGTERM)
        controle(station.wait(60) == 0, 'arrêt propre')
        for p in petits:
            shutil.rmtree(p)
        for p in gros:
            os.rename(os.path.join(dossier, 'cote-' + os.path.basename(p)), p)
        os.unlink(os.path.join(dossier, 'autre'))
        remplir('autre-suite', 9 * MO)  # sous la réserve (9,6 Mio) : trois jours de 2 Mio rendent assez de place
        averti()
        station = lancer()
        attendre('anciens jours effacés', lambda: len(restent()) < 4 and etat()['jours_effaces'], 30)
        r = restent()
        controle(r and r == jours[-len(r):], f'les plus anciens d\'abord, pas plus que nécessaire (restent {len(r)} sur 4)')
        controle(os.path.isdir(attente), 'un jour jamais envoyé au dépôt, même plus ancien, est gardé pour la fin')
        controle(etat()['pct'] < 95 and etat()['dernier_jour'] == jours[3 - len(r)], 'disque repassé sous 95 %')
        controle(bool(attendre('avertissement', alertes, 25)), 'avertissement affiché')
        controle(diffuse(), 'diffusion pendant l\'effacement')
        with open(os.path.join(dossier, 'journal-etats.jsonl'), encoding='utf-8') as f:
            controle('Anciens enregistrements effacés' in f.read(), 'effacement noté au journal des états')

        # Moins que la réserve, et les derniers anciens jours suffisent à s'en éloigner ; puis plus rien à effacer.
        pleins = ['plein0']
        remplir('plein0', 11 * MO)
        attendre('derniers anciens jours effacés', lambda: not restent() and not os.path.exists(attente), 40)
        pleins.append('plein1')
        remplir('plein1', 0)
        attendre('enregistrements en pause', lambda: etat()['etat'] == 'pause', 40)
        controle(all(os.path.isdir(p) for p in veilles), 'la veille reste')
        journal.flush()
        with open(f'/proc/self/fd/{journal.fileno()}', encoding='utf-8', errors='replace') as f:
            lignes = [x for x in f if 'place insuffisante, jour' in x]
        controle(bool(lignes) and f'jour {jour(21)} ' in lignes[-1] and 'jamais envoyé(s) au dépôt : ' in lignes[-1] and
                 not any('jamais envoyé' in x for x in lignes[:-1]), 'jour jamais envoyé effacé en dernier, ses fichiers nommés au journal')
        controle(etat()['etat'] == 'pause', 'disque plein : enregistrements en pause')
        controle(bool(attendre('alerte de pause', lambda: [x for x in alertes() if x['level'] == 'critical'], 25)), 'pause signalée')
        controle(diffuse(8), 'disque plein : la diffusion continue')
        station.send_signal(signal.SIGTERM)
        controle(station.wait(60) == 0, 'arrêt propre, disque plein')
        station = lancer()
        controle(bool(attendre('diffusion après redémarrage, disque plein', diffuse, 40)), 'redémarrage disque plein : diffusion')

        for nom in ['autre-suite', *pleins]:
            os.unlink(os.path.join(dossier, nom))

        attendre('fin de la pause', lambda: etat()['etat'] == 'bien', 25)
        avant = taille()
        controle(bool(attendre('reprise des enregistrements', lambda: taille() > avant, 25)), 'place revenue : enregistrement repris')

        # ---- Retour à la pause : plus rien n'est effacé, même après l'avertissement.
        c, _ = ecrire('/api/vigie/settings', {'enregistrements_plein': 'pause'})
        controle(c == 200, 'retour à la pause')
        garde = ranger('rtcm', 5, '00.rtcm3', b'\0' * 2 * MO)
        averti()
        remplir('dernier', MO)
        attendre('pause', lambda: etat()['etat'] == 'pause' and etat()['choix'] == 'pause', 30)
        time.sleep(12)
        controle(os.path.isdir(garde) and diffuse(), 'retour à la pause : aucun jour effacé, diffusion continue')

        # ---- « Effacer » de nouveau, avec un enregistrement arrêté par son propriétaire : ses jours restent tous.
        c, _ = ecrire('/api/vigie/settings', {'enregistrements_plein': 'effacer'})
        controle(c == 200, '« effacer » choisi de nouveau')
        station.send_signal(signal.SIGTERM)
        controle(station.wait(60) == 0, 'arrêt propre')
        with open(chemin, encoding='utf-8') as f:
            t = f.read()
        with open(chemin, 'w', encoding='utf-8') as f:
            f.write(t.replace('dir = "rtcm"', 'dir = "rtcm"\nenabled = false'))
        os.unlink(os.path.join(dossier, 'dernier'))
        ancien = ranger('rinex', 5, '01.rtcm3', b'\0' * 7 * MO)
        a_moi = ranger('rinex', 6, 'notes.txt', b'\0' * 1024)
        ranger('rinex', 6, '01.rtcm3', b'\0' * MO)
        averti()
        remplir('dernier', 8 * MO)
        station = lancer()
        attendre('jour de l\'enregistrement en marche effacé', lambda: not os.path.exists(ancien), 30)
        time.sleep(12)
        controle(os.path.isdir(garde) and etat()['jours_effaces'] == 1, 'enregistrement arrêté : aucun de ses jours effacé')
        controle(sorted(os.listdir(a_moi)) == ['01.rtcm3', 'notes.txt'], 'jour avec un fichier ajouté par son propriétaire : entier')
        station.send_signal(signal.SIGTERM)
        controle(station.wait(60) == 0, 'arrêt propre')
    finally:
        for p in procs:
            if p.poll() is None:
                p.terminate()
        for p in procs:
            try:
                p.wait(15)
            except subprocess.TimeoutExpired:
                p.kill()
        if ecarts or sys.exc_info()[0]:
            journal.seek(0)
            print(b''.join(journal.readlines()[-40:]).decode('utf-8', 'replace'))
        subprocess.run(['umount', '-l', dossier], check=False)
        os.rmdir(dossier)
    print(f'place des enregistrements : {len(ecarts)} écart(s)')
    return 1 if ecarts else 0


if __name__ == '__main__':
    sys.exit(main())

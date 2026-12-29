#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""`sudo rtkc-station --reset-password` : la commande lancée en root alors que le dossier des
secrets appartient au compte du service, comme sur une Station installée. Les autres cas (saisie,
erreurs) sont dans cli.py, où un seul compte existe.

Écart voulu, vérifié ici : le Rust refuse ce cas (« dossier de secret d'un autre propriétaire »), le
C écrit sous l'identité du compte du service. Les autres écarts voulus sont dits à leur place.

À lancer en root (sinon l'essai échoue, il n'est pas sauté) : il prend de vrais numéros de compte,
sans créer de compte. Tout se passe dans un dossier jetable ; le faux systemctl est seul dans PATH.
Usage : sudo python3 -I mot_de_passe_sudo.py <rtkc-station C> <rtkc-station Rust>"""
import base64
import hashlib
import json
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile

SERVICE, AUTRE = 61234, 61235  # numéros de compte et de groupe, sans nom
CONFIG = '''[station]
name = "Essai"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:5015"
[pipeline.station]
station_id = 12
llh = [45.1, 5.7, 312.4]
[[pipeline.output]]
kind = "ntrip"
host = "caster.example"
mountpoint = "MP1"
password_file = "secrets/caster"
'''
REFUS = "dossier de secret d'un autre propriétaire"
AVERTI_JOURNAL = 'événement non inscrit, journal-etats.jsonl ne peut pas être écrit'
AVERTI_SESSIONS = "sessions.json non effacé (ce n'est pas un fichier ordinaire)"
ANCIEN = 'ancien\n'
COMPTE = {'essais': 0, 'echecs': 0}


def verifier(nom, vrai, detail=''):
    COMPTE['essais'] += 1
    if not vrai:
        COMPTE['echecs'] += 1
        print(f'ÉCHEC {nom} : {detail}')


def poser(chemin, texte, compte, mode=0o600):
    with open(chemin, 'w', encoding='utf-8') as h:
        h.write(texte)
    os.chown(chemin, compte, compte)
    os.chmod(chemin, mode)


def dossier(chemin, compte, mode=0o700):
    os.mkdir(chemin)
    os.chown(chemin, compte, compte)
    os.chmod(chemin, mode)


def droits(chemin):
    s = os.lstat(chemin)
    return s.st_uid, s.st_gid, stat.S_ISREG(s.st_mode), stat.S_IMODE(s.st_mode)


def lire(chemin):
    with open(chemin, encoding='utf-8') as h:
        return h.read()


def arbre(racine):
    """Tout ce qui est sous racine : droits, propriétaire, contenu ou cible du lien."""
    r = {}
    for d, ds, fs in os.walk(racine):
        for n in ds + fs:
            p = os.path.join(d, n)
            s = os.lstat(p)
            contenu = os.readlink(p) if stat.S_ISLNK(s.st_mode) else lire(p) if stat.S_ISREG(s.st_mode) else None
            r[os.path.relpath(p, racine)] = (s.st_uid, s.st_gid, s.st_mode, contenu)
    return r


class Station:
    """Une installation jetable : etc/ (configuration, secrets/) au compte donné."""

    def __init__(self, racine, nom, compte=SERVICE, secrets=True, plus='', droits_secrets=0o700):
        self.d = os.path.join(racine, nom)
        dossier(self.d, 0, 0o755)
        dossier(f'{self.d}/bin', 0, 0o755)
        poser(f'{self.d}/bin/systemctl',
              f'#!/bin/sh\necho "$(/usr/bin/id -u) $(/usr/bin/id -g) $*" >> {self.d}/bin/appels\n', 0, 0o755)
        self.etc = f'{self.d}/etc'
        dossier(self.etc, compte, 0o755)
        poser(f'{self.etc}/station.toml', CONFIG + plus, compte, 0o644)
        self.pw = f'{self.etc}/secrets/ui-password'
        if secrets:
            dossier(f'{self.etc}/secrets', compte, droits_secrets)
            poser(self.pw, ANCIEN, compte)
            poser(f'{self.etc}/secrets/sessions.json', '{}', compte)

    def lancer(self, programme, compte=0):
        identite = {} if compte == 0 else {'user': compte, 'group': compte, 'extra_groups': []}
        return subprocess.run([programme, '--reset-password', '-c', f'{self.etc}/station.toml'], input=b'',
                              cwd=self.d, env={'PATH': f'{self.d}/bin', 'HOME': self.d}, capture_output=True,
                              timeout=300, **identite)

    def reussi(self, nom, p, compte=SERVICE, pw=None):
        pw = pw or self.pw
        sortie, erreurs = p.stdout.decode(), p.stderr.decode()
        verifier(f'{nom}, code', p.returncode == 0, f'{p.returncode} {erreurs}')
        if p.returncode != 0:
            return  # rien d'écrit : le reste n'a pas de sens
        verifier(f'{nom}, fichier', droits(pw) == (compte, compte, True, 0o600), droits(pw))
        verifier(f'{nom}, dossier', droits(os.path.dirname(pw)) == (compte, compte, False, 0o700),
                 droits(os.path.dirname(pw)))
        tire = re.search(r'mot de passe de la station : (\S{20})\n', sortie)
        ligne = lire(pw).rstrip('\n').split('$')
        bon = tire and len(ligne) == 4 and ligne[0] == 'pbkdf2-sha256' and hashlib.pbkdf2_hmac(
            'sha256', tire[1].encode(), base64.b64decode(ligne[2]), int(ligne[1])) == base64.b64decode(ligne[3])
        verifier(f'{nom}, mot de passe affiché = mot de passe écrit', bon, (sortie, ligne))
        verifier(f'{nom}, appareils déconnectés', not os.path.lexists(f'{self.etc}/secrets/sessions.json'))
        restes = [n for n in os.listdir(os.path.dirname(pw)) if n != os.path.basename(pw)]
        verifier(f'{nom}, rien de plus dans le dossier', restes == [], restes)

    def refuse(self, nom, p, avant, texte=REFUS):
        verifier(f'{nom}, refus', p.returncode == 1 and texte in p.stderr.decode(), (p.returncode, p.stderr.decode()))
        verifier(f'{nom}, rien de changé', arbre(self.d) == avant, arbre(self.d))


def essais(racine, c, rust):
    # Le cas annoncé par le guide et par la page.
    s = Station(racine, 'sudo')
    p = s.lancer(c)
    s.reussi('sudo', p)
    journal = f'{s.etc}/journal-etats.jsonl'
    verifier('sudo, journal au compte du service',
             os.path.exists(journal) and droits(journal)[:3] == (SERVICE, SERVICE, True))
    verifier('sudo, événement noté',
             os.path.exists(journal) and json.loads(lire(journal))['subject'] == 'securite')
    appels = f'{s.d}/bin/appels'
    verifier('sudo, aucun avertissement', 'attention' not in p.stderr.decode(), p.stderr.decode())
    verifier('sudo, service relancé en root',
             os.path.exists(appels) and lire(appels) == '0 0 try-restart rtkc-station.service\n')

    # Écart voulu : le même cas avec le Rust.
    s = Station(racine, 'rust')
    avant = arbre(s.d)
    s.refuse('Rust avec sudo', s.lancer(rust), avant)

    # Dossiers à créer, chemin choisi dans la configuration.
    s = Station(racine, 'sans-secrets', secrets=False)
    s.reussi('dossier absent', s.lancer(c))
    choix = f'{s.etc}/acces-local.json'
    verifier('dossier absent, accès local gardé, au compte du service',
             os.path.exists(choix) and droits(choix) == (SERVICE, SERVICE, True, 0o600)
             and json.loads(lire(choix)) == {'required': False})
    s = Station(racine, 'chemin', plus='[api]\npassword_file = "autre/pw"\n')
    s.reussi('password_file', s.lancer(c), pw=f'{s.etc}/autre/pw')
    verifier('password_file, ancien fichier gardé', lire(s.pw) == ANCIEN)

    # Installation entièrement à root : comme avant.
    s = Station(racine, 'tout-root', compte=0)
    s.reussi('tout à root', s.lancer(c), compte=0)

    # Aucun lien suivi.
    for cible, compte in (('root', 0), ('service', SERVICE)):
        s = Station(racine, f'lien-dossier-{cible}', secrets=False)
        dossier(f'{s.d}/ailleurs', compte)
        poser(f'{s.d}/ailleurs/ui-password', ANCIEN, compte)
        os.symlink(f'{s.d}/ailleurs', f'{s.etc}/secrets')
        avant = arbre(s.d)
        s.refuse(f'secrets/ est un lien ({cible})', s.lancer(c), avant, 'écriture refusée')
    s = Station(racine, 'lien-fichier')
    poser(f'{s.d}/a-root', ANCIEN, 0)
    os.unlink(s.pw)
    os.symlink(f'{s.d}/a-root', s.pw)
    s.reussi('ui-password est un lien', s.lancer(c))
    verifier('ui-password est un lien, cible intacte', lire(f'{s.d}/a-root') == ANCIEN)
    s = Station(racine, 'lien-journal')
    poser(f'{s.d}/a-root', ANCIEN, 0)
    os.symlink(f'{s.d}/a-root', f'{s.etc}/journal-etats.jsonl')
    s.reussi('le journal est un lien', s.lancer(c))
    verifier('le journal est un lien, cible intacte', lire(f'{s.d}/a-root') == ANCIEN)

    # Fichier rangé chez un autre compte, ou chez root : refus.
    for chez, compte in (('un autre compte', AUTRE), ('root', 0)):
        s = Station(racine, f'chez-{compte}', plus=f'[api]\npassword_file = "{racine}/chez-{compte}/x/pw"\n')
        dossier(f'{s.d}/x', compte, 0o755)
        poser(f'{s.d}/x/pw', ANCIEN, compte)
        avant = arbre(s.d)
        s.refuse(f'password_file chez {chez}', s.lancer(c), avant)

    # secrets/ à root, ou à un autre compte, dans une configuration au compte du service : ce compte ne
    # pourrait pas lire le mot de passe. Refus avant toute écriture (le Rust, à root, annonce un succès).
    for chez, compte in (('root', 0), ('un autre compte', AUTRE)):
        s = Station(racine, f'secrets-{compte}')
        for n in ('', '/ui-password', '/sessions.json'):
            os.chown(f'{s.etc}/secrets{n}', compte, compte)
        avant = arbre(s.d)
        s.refuse(f'secrets/ chez {chez}', s.lancer(c), avant)
    s = Station(racine, 'secrets-rust')
    os.chown(f'{s.etc}/secrets', 0, 0)
    p = s.lancer(rust)
    verifier('Rust, secrets/ à root, succès', p.returncode == 0 and droits(s.pw)[0] == 0, (p, droits(s.pw)))

    # Configuration à root, sans secrets/ : le compte du service n'est pas connu, même si password_file
    # est dans un dossier à lui.
    s = Station(racine, 'conf-root', compte=0, secrets=False,
                plus=f'[api]\npassword_file = "{racine}/conf-root/x/pw"\n')
    dossier(f'{s.d}/x', SERVICE)
    avant = arbre(s.d)
    s.refuse('configuration à root, password_file au service', s.lancer(c), avant)

    # Journal que le service ne peut pas écrire : le mot de passe change, l'oubli se dit.
    s = Station(racine, 'journal-root')
    poser(f'{s.etc}/journal-etats.jsonl', ANCIEN, 0)
    p = s.lancer(c)
    s.reussi('journal à root', p)
    verifier('journal à root, averti', AVERTI_JOURNAL in p.stderr.decode(), p.stderr.decode())
    verifier('journal à root, intact', lire(f'{s.etc}/journal-etats.jsonl') == ANCIEN)

    # sessions.json qui n'est pas un fichier : le mot de passe tiré est affiché, le service relancé.
    # Le Rust échoue après avoir changé le mot de passe, sans l'afficher (configuration à root).
    for nom, programme, compte in (('C', c, SERVICE), ('Rust', rust, 0)):
        s = Station(racine, f'sessions-{nom}', compte=compte)
        sessions = f'{s.etc}/secrets/sessions.json'
        os.unlink(sessions)
        dossier(sessions, compte)
        p = s.lancer(programme)
        verifier(f'{nom}, sessions.json est un dossier, mot de passe changé', lire(s.pw) != ANCIEN)
        if nom == 'Rust':
            verifier('Rust, sessions.json est un dossier, échec muet', p.returncode == 1 and not p.stdout, p)
            continue
        verifier('sessions.json est un dossier, averti', AVERTI_SESSIONS in p.stderr.decode(), p.stderr.decode())
        verifier('sessions.json est un dossier, relancé', os.path.exists(f'{s.d}/bin/appels'))
        os.rmdir(sessions)
        s.reussi('sessions.json est un dossier', p)

    # Sans sudo : le compte du service peut, un autre compte non.
    s = Station(racine, 'service')
    s.reussi('compte du service', s.lancer(c, SERVICE))
    s = Station(racine, 'autre', droits_secrets=0o755)
    avant = arbre(s.d)
    s.refuse('autre compte', s.lancer(c, AUTRE), avant)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    if os.geteuid() != 0:
        sys.exit('mot_de_passe_sudo.py : à lancer en root (sudo)')
    racine = tempfile.mkdtemp(prefix='rtkc-mdp-')
    try:
        os.chmod(racine, 0o755)
        # Copies lisibles par les comptes de l'essai.
        for k, nom in ((1, 'c'), (2, 'rust')):
            shutil.copyfile(sys.argv[k], f'{racine}/{nom}-rtkc-station')
            os.chmod(f'{racine}/{nom}-rtkc-station', 0o755)
        essais(racine, f'{racine}/c-rtkc-station', f'{racine}/rust-rtkc-station')
    finally:
        shutil.rmtree(racine)
    print(f"mot de passe avec sudo : {COMPTE['essais']} vérifications, {COMPTE['echecs']} échec(s)")
    sys.exit(1 if COMPTE['echecs'] else 0)


main()

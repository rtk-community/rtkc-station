#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
"""Jeux de comparaison du groupe « Réglages » de la Station (tests/vigie/reglages*.json) : réponses de
l'API de la Station C (format exact relevé sur la vraie Station d'essai : /api/settings,
/api/vigie/reglages, /api/vigie/settings, /api/position, /api/antennes, /api/pairing/poll) qui donnent
les valeurs des maquettes (docs/maquettes/station-accueil/vigie/reglages*.html : Ferme des
Quatre-Vents, trois récepteurs Toit nord, Mât sud, Banc d'essai, hub en 8443…), pour le
banc scripts/vigie-comparer.cjs (protocole, septième amendement). En-tête commun (/api/status,
/api/vigie, /api/agents) : celui des jeux de l'Accueil (tests/vigie/accueil.json). Rien de ces jeux
n'est servi par la Station : ils la remplacent pendant la mesure seulement. Adresses : locales seulement
(127.0.0.1 et 127.0.0.2, voir LOCALES), aucun nom de domaine extérieur, même fictif ; les textes ne
comptent pas dans la mesure (protocole, C1).

Usage : python3 tools/vigie_jeux_reglages.py   (récrit les jeux du groupe, avec leurs écarts)."""
import copy
import json
import re
from pathlib import Path

ICI = Path(__file__).resolve().parent.parent / 'tests' / 'vigie'
DEC = 'septième amendement du protocole (16/12/2026)'
DEC_D6 = 'D6 (texte, données et formulaires réels) ; ' + DEC
NOMS = {'North roof': 'Toit nord', 'South mast': 'Mât sud', 'Test bench': "Banc d'essai",
        'Receiver 1 · North roof': 'Receiver 1 · Toit nord', 'Receiver 2 · South mast': 'Receiver 2 · Mât sud',
        'Receiver 3 · Test bench': "Receiver 3 · Banc d'essai"}


# Adresses des jeux : locales seulement. L'en-tête commun repris de l'Accueil porte encore les noms de
# la maquette ; ils sont remplacés ici, dans tout texte du jeu.
HUB = '127.0.0.1:8443'
HUB_URL = 'https://' + HUB
CASTER = '127.0.0.1'
SECOURS = '127.0.0.2'
LOCALES = {'hub': '127.0.0.1', 'caster': CASTER, 'secours': SECOURS}
NOM_FICTIF = re.compile(r'\b(hub|caster|secours)\.[a-z]+\.example\b')


def locales(o):
    if isinstance(o, str):
        return NOM_FICTIF.sub(lambda m: LOCALES[m.group(1)], o)
    if isinstance(o, list):
        return [locales(x) for x in o]
    if isinstance(o, dict):
        return {k: locales(v) for k, v in o.items()}
    return o


def commun():
    a = json.loads((ICI / 'accueil.json').read_text())['api']
    c = {k: a[k] for k in ('/api/status', '/api/vigie', '/api/agents')}
    # Les maquettes du groupe montrent deux alertes en cours (cloche et onglet « Diagnostics », pastille
    # orange « 2 ») : les deux alertes du jeu de l'Accueil en alerte (accueil-alerte.html).
    c['/api/agents'] = json.loads((ICI / 'accueil-alerte.json').read_text())['api']['/api/agents']
    return c


def sortie_rinex(i, keep=400):
    return {'dir': 'archives', 'enabled': True, 'gzip': True, 'hatanaka': True, 'index': i, 'interval_s': 1.0, 'keep_days': keep,
            'kind': 'rinex', 'label': 'rinex 4.02 horaire archives', 'marker': None, 'period': 'hourly', 'push': None, 'version': '4.02'}


def sortie_ntrip(i, hote, mp, actif=True):
    return {'antenna': 'declared', 'drop_types': [], 'enabled': actif, 'has_password': True, 'host': hote, 'index': i, 'keep_types': [],
            'kind': 'ntrip', 'label': f'ntrip v2 tls {hote}:2101/{mp}', 'mountpoint': mp, 'name': None, 'port': 2101, 'tls': True,
            'user': 'qvnt', 'version': 2}


def station(antenne, serie, h, pco, sid, groupe=None):
    return {'antenna': antenne, 'antenna_group': groupe, 'antenna_height_m': h, 'antenna_serial': serie, 'frame': 'ITRF2020',
            'has_position': True, 'origin': 'rapport IGN', 'pco_l1_neu_mm': pco, 'receiver': None, 'station_id': sid}


def chaine(cid, dev, baud, mp, sid, st, lien=None):
    return {'complete': [], 'derived': False, 'enabled': True, 'failover_after_s': 10, 'hub': False, 'hub_link': lien, 'id': cid,
            'inputs': [{'baud': baud, 'device': dev, 'kind': 'serial', 'label': f'série {dev}', 'role': 'receiver'}], 'monitor': None,
            'outputs': [sortie_rinex(0), sortie_ntrip(1, CASTER, mp), sortie_ntrip(2, SECOURS, mp),
                        {'enabled': False, 'index': 3, 'kind': 'tcp_server', 'label': 'serveur tcp 192.0.2.30:5018',
                         'listen': '192.0.2.30:5018', 'max_clients': 8}],
            'secours': [], 'station': st}


LIEN = {'has_ca': True, 'receiver_updates': False, 'telemetry': True, 'update': True, 'update_key_pinned': False,
        'url': HUB_URL}


def reglages(lies=(), fonctions=False):
    ch = [chaine('toit', '/dev/ttyACM0', 921600, 'QVNT', 2417, station('SEPCHOKE_B3E6 SPKE', '5427', 1.62, [0.6, -0.3, 88.4], 2417)),
          chaine('mat', '/dev/ttyUSB0', 460800, 'QVNS', 2418, station('TRM159900.00 NONE', '1440', 1.05, [1.2, 0.4, 66.1], 2418)),
          chaine('banc', '/dev/ttyAMA0', 115200, 'QVNE', 2419, station('HXCCGX601A HXCS', '88', 0.42, [0.2, 0.1, 52.0], 2419))]
    if fonctions:
        # État des fonctions de la maquette « Avancé » (contrôle
        # croisé et complément activés, secours coupé) : le banc d'essai partage l'antenne du mât
        # (même groupe d'antenne) et complète le mât.
        ch[2]['station'] = station('TRM159900.00 NONE', '1440', 1.05, [1.2, 0.4, 66.1], 2419, 'mat-sud')
        ch[1]['station']['antenna_group'] = 'mat-sud'
        ch[2]['complete'] = ['mat']
    for q in ch:
        if q['id'] in lies:
            q['hub_link'] = dict(LIEN)
    # Chaque liaison au hub est notée dans le journal des réglages
    # (texte exact de la Station C, st_settings.c : « liaison appairée de la chaîne … ») ; dates de la
    # colonne « Depuis » des maquettes (2 mai, 14 sept.) et, pour le banc, le 6 décembre.
    MPS = {'toit': 'QVNT', 'mat': 'QVNS', 'banc': 'QVNE'}
    quand = {'toit': '2026-05-02T08:00:00Z', 'mat': '2026-09-14T08:00:00Z', 'banc': '2026-12-06T09:24:00Z'}
    appaire = [{'at_utc': quand[q['id']], 'backup': 'station.toml.avant-reglage-' + quand[q['id']].replace('-', '').replace(':', '')[:-1] + 'Z',
                'what': f"liaison appairée de la chaîne {q['id']} ; caster du hub : "
                f"{q['id']} → {MPS[q['id']]}"}
               for q in ch if q['id'] in lies]
    return {
        'auto_receivers': False, 'copies': [{'modified_utc': '2026-12-06T09:12:40Z', 'name': 'station.toml.avant-reglage-20261206T091240Z',
                                            'size': 1946}],
        'detected': [], 'devices': {'by_id_dir': '/dev/serial/by-id', 'devices': [], 'missing': []}, 'edition': 'station',
        'journal': sorted(appaire + [{'at_utc': '2026-12-06T09:12:40Z', 'backup': 'station.toml.avant-reglage-20261206T091240Z',
                                      'what': 'chaîne toit : antenne SEPCHOKE_B3E6 SPKE, hauteur 1.62 m'}],
                          key=lambda x: x['at_utc'], reverse=True),
        'login': {'read_protected': False}, 'max_outputs': None, 'mode': 'pro',
        'notify': {'channels': {'email_from': 'station@exemple.fr', 'email_password': False, 'email_smtp': 'smtp://smtp.exemple.fr:587',
                                'email_to': 'station@exemple.fr', 'email_user': None, 'min_level': 'warning',
                                'ntfy': 'http://127.0.0.1:8090/qvnt', 'ntfy_token': False, 'quiet_s': 1800, 'resolved': True,
                                'telegram_chat_id': None, 'telegram_token': False, 'webhook': None, 'webhook_token': False},
                   'enabled': True, 'failed': 0, 'journal_error': None, 'last_error': None, 'last_sent': None, 'pending': 0, 'sent': 0},
        'pairing_hint': {'known': [HUB_URL], 'last': HUB_URL},
        'ports': [{'label': 'Septentrio mosaic-X5', 'path': '/dev/ttyACM0', 'used': True},
                  {'label': 'Unicore UM980', 'path': '/dev/ttyUSB0', 'used': True},
                  {'label': 'Quectel LC29H', 'path': '/dev/ttyAMA0', 'used': True}][:len(ch)],
        'ssr_state': None, 'station': {'name': 'Ferme des Quatre-Vents', 'tagline': 'RTKC Station'}, 'pipelines': ch}


def vue_reglages(lies=(), flux=None):
    ids = ['toit', 'mat', 'banc']
    mps = {'toit': 'QVNT', 'mat': 'QVNS', 'banc': 'QVNE'}
    rx = {'toit': 'Septentrio mosaic-X5', 'mat': 'Unicore UM980', 'banc': 'Quectel LC29H'}
    return {'pairing': {'flow': flux,
                        'hubs': [{'ca_sha256': '3F:9A:0C:44:81:7B:D2:19:5E:A6:30:C8:11:9F:72:E4:05:B3:6D:28:9A:C1:47:FE:E0:12:5B:83:D9:6A:C2:1E',
                                  'events': True, 'metadata': True, 'pipeline': i, 'receiver_updates': False, 'reports': True,
                                  'telemetry': True, 'token': True, 'update': True, 'url': HUB_URL}
                                 for i in ids if i in lies],
                        'previews': [{'lat': 47.37, 'lon': -1.43, 'mountpoints': [mps[i]], 'pipeline': i, 'receivers': [rx[i]]} for i in ids]},
            'technique': {'log_level': 'info', 'log_source': 'défaut', 'ntp_servers': ['pool.ntp.org'],
                          'ntp_source': '/etc/chrony/chrony.conf', 'timezone': 'Europe/Paris', 'timezone_source': '/etc/localtime'}}


def vigie_settings():
    return {'code': 'QVNT', 'commune': 'Saint-Mars-du-Désert', 'duree_jours': 182, 'historiques': False, 'journal_acces': False,
            'labels': {'toit': 'Toit nord', 'mat': 'Mât sud', 'banc': "Banc d'essai"}, 'pays': 'France'}


def position():
    a = json.loads((ICI / 'accueil.json').read_text())['api']
    return a.get('/api/position', {'pipelines': []})


ANTENNES = {'adresse': 'https://files.igs.org/pub/station/general/igs20.atx', 'adresse_defaut': 'https://files.igs.org/pub/station/general/igs20.atx',
            'en_cours': False, 'erreur': None, 'essai_le': None, 'fichier': None, 'source': 'IGS (International GNSS Service)',
            'telechargement': False}
LOGIN = {'configured': True, 'forgot_email': False, 'logged_in': True, 'read_protected': False, 'sessions': [], 'setup_allowed': False}


def ec(sel, crit, raison, dec=DEC):
    return {'selecteur': sel, 'critere': crit, 'raison': raison, 'decision': dec}


SWITCH = ec('main [role=img]', 'C1', 'interrupteur de la maquette (role=img, dessin) : sur la vraie page, un vrai interrupteur '
            '(role=switch, aria-checked, clavier), amendement 4 du protocole', DEC)
SAUVE = ec('main div.save', 'C1', "barre « Enregistrer » : la maquette montre des changements en cours (champs modifiés, valeur "
           "refusée) ; la vraie page, ouverte sans saisie, montre « Aucun changement » (la saisie n'est pas rejouée par le banc)", DEC_D6)
MODIF = ec('main div.fd.mod, main div.fd.bad', 'C1', "champs « modifié » / « refusé » de la maquette : état d'une saisie en cours, "
           'absent de la page ouverte sans saisie', DEC_D6)
# La maquette reglages.html dessine une saisie en cours (pastille
# « 3 changements non enregistrés », champs modifiés et refusés, barre « Enregistrer » avec ses deux
# boutons). La page ouverte sans saisie ne peut pas la montrer (le banc ne rejoue pas la saisie,
# protocole, « Limites ») ; l'essai Chromium test-station-vigie-reglages.cjs montre qu'après une
# saisie, la page dessine cet état. Un écart par élément et par critère, rien au-delà.
SAISIE_R = ("saisie en cours dessinée par la maquette (« 3 changements non enregistrés ») : la page ouverte sans "
            "saisie montre « À jour » ; état prouvé après saisie par test-station-vigie-reglages.cjs")
SAISIE = [
    ec('main div.ph > div:nth-child(2) > span:first-child', 'C1', 'pastille ' + SAISIE_R, DEC_D6),
    ec('main div.ph > div:nth-child(2) > span:first-child', 'C2', 'pastille ' + SAISIE_R, DEC_D6),
    ec('main div.ph > div:nth-child(2) > span:first-child > svg, main div.save > svg', 'C1', 'icône « attention » de la ' + SAISIE_R, DEC_D6),
    ec('main div.ph > div:nth-child(2) > span:first-child > svg, main div.save > svg', 'C2', 'icône « attention » de la ' + SAISIE_R, DEC_D6),
    ec('main div.ph > div:nth-child(2) > span:first-child > svg > path, main div.save > svg > path', 'C1', 'tracé de l\'icône, ' + SAISIE_R, DEC_D6),
    ec('main div.ph > div:nth-child(2) > span:first-child > svg > path, main div.save > svg > path', 'C2', 'tracé de l\'icône, ' + SAISIE_R, DEC_D6),
    ec('main div.save', 'C2', 'barre « Enregistrer » (ombre portée), ' + SAISIE_R, DEC_D6),
    ec('main div.save > button', 'C1', 'boutons « Annuler » et « Enregistrer », ' + SAISIE_R, DEC_D6),
    ec('main div.fd.mod > label, main div.fd.bad > label', 'C2', 'étiquette d\'un champ modifié ou refusé, ' + SAISIE_R, DEC_D6),
    ec('main div.fd.mod > input, main div.fd.mod > select', 'C2', 'champ modifié ou refusé, ' + SAISIE_R, DEC_D6),
    ec('main div.fd.bad > span.hint', 'C2', 'explication d\'un champ refusé, ' + SAISIE_R, DEC_D6),
]
NAV = ec('main > div:nth-child(2)', 'C1', "navigation « Maquette, autres états » : propre à la maquette ; la vraie page montre l'état "
         'réel de la Station (une seule page, son état vient de /api/vigie/reglages et /api/pairing/poll)', DEC_D6)


def jeu(nom, page, maquette, api, ecarts):
    api = dict(commun(), **api)
    d = {'page': page, 'maquette': maquette, 'api': locales(api), 'noms_propres': NOMS, 'ecarts': ecarts}
    (ICI / f'{nom}.json').write_text(json.dumps(d, ensure_ascii=False, indent=1) + '\n')


def main():
    # Une seule Station, toutes les fonctions pour tous (décision du propriétaire du 16/12/2026) : plus de
    # jeux « -simple ».
    base = {'/api/settings': reglages(), '/api/position': position(), '/api/antennes': ANTENNES}
    jeu('reglages', 'reglages.html', 'reglages.html', base, [SWITCH, SAUVE, MODIF] + SAISIE)
    jeu('reglages-station', 'reglages-station.html', 'reglages-station.html',
        {'/api/settings': reglages(lies=('toit',)), '/api/vigie/settings': vigie_settings(), '/api/login': LOGIN,
         '/api/vigie/reglages': vue_reglages(lies=('toit',)), '/api/antennes': ANTENNES},
        [ec('main div.g > section.p:nth-child(4) input', 'C1', 'mots de passe : champs type=password (saisie masquée), la maquette les dessine '
            'en champs simples', DEC_D6),
         ec('main section.p.c6:nth-child(2) > div:first-child > span:nth-child(3)', 'C2', "maquette incohérente : en anglais, la "
            "carte « Hub » garde le mot français « relié » ; la page écrit « linked » (marge gauche automatique, autre longueur)",
            'D7 (maquette incohérente) ; ' + DEC)])
    av = [SWITCH, ec('main section.p.c5 > div.fg > div.fd:nth-child(2)', 'C1', "« Technique » : valeurs de la machine en lecture "
                     "seule (le niveau du journal et le fuseau horaire se règlent sur la machine, pas par la Station) ; chaque liste "
                     "n'a qu'une option, les deux listes sont pareilles et comptent pour une (la maquette en propose 3 et 2)",
                     'D7 (fonction impossible) ; ' + DEC),
          # Huitième amendement du protocole (17/12/2026) : lignes d'interrupteur comptées.
          ec('main section.p.c7 > div:nth-child(2)', 'C1', "ligne « Mode pro » des « Fonctions » : plus de mode simple ni "
             "d'interrupteur « Mode pro », toutes les fonctions sont là d'origine ; la page a une ligne d'interrupteur de moins "
             "que le dessin", "décision du propriétaire du 16/12/2026 (tout est pro d'origine, une seule Station)")]
    jeu('reglages-avance', 'reglages-avance.html', 'reglages-avance.html',
        {'/api/settings': reglages(fonctions=True), '/api/vigie/reglages': vue_reglages()}, av)
    jeu('reglages-donnees', 'reglages-donnees.html', 'reglages-donnees.html', {'/api/vigie/settings': vigie_settings()},
        [SWITCH,
         ec('main section.p.c12:nth-child(3) > div.fg', 'C1', "« Valeur refusée » : la maquette dessine un exemple d'erreur "
            'dans un formulaire ; la page ouverte sans saisie dit en une phrase qu\'aucune valeur n\'a été refusée', DEC_D6),
         ec('main section.p.c12:nth-child(3) > div:first-child > span:nth-child(3)', 'C1', "« exemple d'erreur » : mention de la "
            'maquette sur son exemple, sans objet sur la page (aucune valeur refusée)', DEC_D6),
         ec('main div.save > button', 'C2', "maquette incohérente : en anglais, le bouton garde le mot français « Enregistrer » ; "
            'la page écrit « Save » (largeur du bouton)', 'D7 (maquette incohérente) ; ' + DEC)])
    # Appairage : quatre états, une seule page (son état vient de la Station).
    flux = {'code': 'K7Q2-9XMP', 'pipelines': ['banc'], 'remaining_ms': 462000, 'ttl_ms': 600000}
    lies = ('toit', 'mat')
    ap = [NAV]
    # Gel des jeux (finitions 2, 17/12) : mention à droite du titre du tableau des récepteurs (adresse du hub,
    # marge gauche automatique) ; l'adresse locale des jeux (127.0.0.1:8443) n'a pas la longueur du nom de la
    # maquette.
    adresse = ec('main section.p.c12 > div:first-child > span:nth-child(3)', 'C2', "longueur de l'adresse locale : la mention "
                 "à droite du titre du tableau donne l'adresse du hub ; les jeux n'emploient que des adresses locales "
                 "(127.0.0.1:8443), d'une autre longueur que le nom de la maquette (marge gauche automatique)",
                 'consigne des finitions de la Station (17/12/2026) : adresses locales seulement dans les jeux ; D6')
    jeu('reglages-appairage', 'reglages-appairage.html', 'reglages-appairage.html',
        {'/api/settings': reglages(lies=lies), '/api/vigie/reglages': vue_reglages(lies=lies, flux=flux),
         '/api/pairing/poll': {'state': 'pending', 'hub': HUB}}, ap + [adresse])
    refus = copy.deepcopy(ap) + [ec('main div.fd.mod', 'C1', "« Nom de base proposé » modifié dans la maquette : le nom de base "
                                    "est choisi par le hub (la Station le propose d'après le récepteur), la page le montre en "
                                    'lecture seule', DEC_D6)]
    jeu('reglages-appairage-refuse', 'reglages-appairage.html', 'reglages-appairage-refuse.html',
        {'/api/settings': reglages(lies=lies), '/api/vigie/reglages': vue_reglages(lies=lies, flux=flux),
         '/api/pairing/poll': {'state': 'refused', 'code': 'K7Q2-9XMP', 'decision': {
             'reason': 'Le nom QVNE est déjà pris par une base de Nantes. Proposez QVNB, merci.'}}}, refus + [adresse])
    jeu('reglages-appairage-debut', 'reglages-appairage.html', 'reglages-appairage-debut.html',
        {'/api/settings': reglages(lies=lies), '/api/vigie/reglages': vue_reglages(lies=lies)}, ap + [adresse])
    tous = ('toit', 'mat', 'banc')
    jeu('reglages-appairage-relie', 'reglages-appairage.html', 'reglages-appairage-relie.html',
        {'/api/settings': reglages(lies=tous), '/api/vigie/reglages': vue_reglages(lies=tous)}, ap + [adresse])
    # Récepteurs 2 et 3.
    for n in (2, 3):
        jeu(f'reglages-r{n}', f'reglages-r{n}.html', f'reglages-r{n}.html',
            {'/api/settings': reglages(), '/api/position': position(), '/api/antennes': ANTENNES}, [SWITCH])
    # Catalogue des états sans donnée : la page dit l'état actuel du bloc (ici : avec données).
    jeu('reglages-etats-vides', 'reglages-etats-vides.html', 'reglages-etats-vides.html',
        {'/api/settings': reglages(lies=('toit',)), '/api/vigie/reglages': vue_reglages(lies=('toit',))}, [])

if __name__ == '__main__':
    main()

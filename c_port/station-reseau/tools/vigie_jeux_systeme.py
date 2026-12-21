#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Jeux de comparaison des pages « Système » de la Station (tests/vigie/systeme*.json) : réponses de
l'API de la Station qui donnent les valeurs de la maquette (docs/maquettes/station-accueil/vigie/,
generateur/subpages.py sys_*, complements.py), pour le banc scripts/vigie-comparer.cjs (protocole,
septième amendement). La base commune (état, identité, agents : Ferme des Quatre-Vents, trois
récepteurs) est celle des jeux de l'Accueil (tools/vigie_jeux_accueil.py). Rien de ces jeux n'est
servi par la Station : ils la remplacent pendant la mesure seulement.

Usage : python3 tools/vigie_jeux_systeme.py   (récrit les jeux, avec leurs écarts : ECARTS)."""
import importlib.util
import json
import math
from datetime import datetime, timezone
from pathlib import Path

OUTILS = Path(__file__).resolve().parent
_spec = importlib.util.spec_from_file_location('vigie_jeux_accueil', OUTILS / 'vigie_jeux_accueil.py')
ACC = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ACC)
ICI, MAINTENANT = ACC.ICI, ACC.MAINTENANT
JOUR = 86400


def utc(y, mo, d, h=0, mi=0):
    return datetime(y, mo, d, h, mi, tzinfo=timezone.utc)


def iso(t):
    return t.strftime('%Y-%m-%dT%H:%M:%SZ')


def ms(t):
    return int(t.timestamp() * 1000)


RX = [('toit', '/dev/ttyACM0', 'SEPCHOKE_B3E6 SPKE', 'QVNT'), ('mat', '/dev/ttyUSB0', 'HXCCGX601A HXCS', 'QVNS'),
      ('banc', '/dev/ttyAMA0', 'TWIVSP6037L NONE', 'QVNE')]
SYSTEME = {"os": "Debian GNU/Linux 13 (trixie)", "edition_name": "Station", "pid": 812, "executable": "/usr/local/bin/station",
           "config": "/etc/station/station.toml", "state_dir": "/var/lib/station", "power_helper": True,
           "started_at_utc": iso(datetime.fromtimestamp(MAINTENANT / 1000 - 41 * JOUR, timezone.utc)),
           "ab": {"current": "2.8.1", "previous": "2.8.0", "installed": ["2.8.0", "2.8.1"]},
           "last_restart": {"cause": "mise à jour (2.8.0 → 2.8.1)", "kind": "update", "previous_exit_ms": ms(utc(2026, 11, 12, 8, 30)), "previous_version": "2.8.0"},
           "hub_updates": [{"pipeline": "mat", "receiver_update": {"version": "1.1.6"}}],
           "storage": {"available": True, "migration_available": False, "placements": [],
                       "disks": [{"device": "/dev/mmcblk0", "kind": "SD", "size_bytes": 32_000_000_000, "smart": "passed", "smart_reason": None,
                                  "volumes": [{"mount": "/", "total_bytes": 31_000_000_000, "free_bytes": 22_000_000_000, "used_pct": 29.0, "alert": "ok", "writable": True}]},
                                 {"device": "/dev/sda", "kind": "SSD", "size_bytes": 96_000_000_000, "smart": "passed", "smart_reason": None,
                                  "volumes": [{"mount": "/var/lib/station", "total_bytes": 96_000_000_000, "free_bytes": 58_000_000_000, "used_pct": 39.6,
                                               "alert": "ok", "writable": True}]}]}}


def monitor():
    return {"host": {"hostname": "qvnt", "kernel": "6.12.47+rpt-rpi-2712", "cpus": 4, "load": [0.31, 0.28, 0.25], "model": "Raspberry Pi 5, 4 Go",
                     "uptime_s": 41 * JOUR + 3600, "cpu_pct": 12.0, "temp_c": 46.0, "mem_total_mb": 3815, "mem_used_pct": 41.0, "station_rss_mb": 88,
                     "clock_synced": True, "power_measured": True, "power": [{"label": "", "value": "5,1 V"}]}}


def historique():
    t0 = MAINTENANT - JOUR * 1000
    t = [t0 + i * 900000 for i in range(96)]
    cpu = [round(10 + 3 * math.sin(i / 7), 1) for i in range(96)]
    cpu[42] = 41.0
    temp = [round(45 + 2 * math.sin(i / 11), 1) for i in range(96)]
    mem = [round(40 + math.sin(i / 13), 1) for i in range(96)]
    return {"t": t, "cpu": cpu, "temp": temp, "mem": mem}


def diagnostics():
    return {"host": {"model": "Raspberry Pi 5 Model B Rev 1.0", "uptime_s": 41 * JOUR + 3600, "power": {"kernel_undervoltage": 0}, "checks": [], "usb": [],
                     "disks": [{"device": "/dev/sda", "kind": "SSD", "model": "USB disk", "size_bytes": 96_000_000_000, "smart": "passed", "usb": True, "volumes": []}],
                     "boots": [{"id": "c", "started_ms": ms(utc(2026, 11, 19, 22, 1)), "last_seen_ms": MAINTENANT, "end": None},
                               {"id": "b", "started_ms": ms(utc(2026, 11, 12, 8, 30)), "last_seen_ms": ms(utc(2026, 11, 19, 21, 50)), "end": "brutale"},
                               {"id": "a", "started_ms": ms(utc(2026, 10, 26, 7, 12)), "last_seen_ms": ms(utc(2026, 11, 12, 8, 29)), "end": "propre"}]},
            "network": {"checks": [], "route_v4": {"gateway": "192.0.2.1", "iface": "eth0"},
                        "interfaces": [{"name": "eth0", "addresses": ["192.0.2.47"], "carrier": True, "speed_mbps": 1000, "state": "up", "wireless": False, "wifi_quality": None},
                                       {"name": "wwan0", "addresses": ["198.51.100.9"], "carrier": True, "speed_mbps": None, "state": "up", "wireless": False, "wifi_quality": None},
                                       {"name": "wlan0", "addresses": [], "carrier": False, "speed_mbps": None, "state": "down", "wireless": True, "wifi_quality": None}]}}


def reglages():
    pipes = []
    for cid, port, ant, mp in RX:
        pipes.append({"id": cid, "inputs": [{"kind": "serial", "address": port, "label": "série " + port}],
                      "outputs": [{"kind": "rinex", "index": 0, "keep_days": 60, "dir": "rinex-" + cid, "version": "3.04", "period": "1h", "interval_s": 30,
                                   "gzip": True, "hatanaka": False, "marker": mp, "label": "RINEX " + cid},
                                  {"kind": "file", "index": 1, "keep_days": 14, "dir": "archives-" + cid, "label": "fichiers " + cid}],
                      "station": {"antenna": ant}})
    copies = [{"name": "station.toml.avant-reglage-20261205-184100", "modified_utc": "2026-12-05T17:41:00Z", "size": 48_000},
              {"name": "station.toml.avant-reglage-20261112-092800", "modified_utc": "2026-11-12T08:28:00Z", "size": 46_000}]
    journal = [{"at_utc": "2026-11-12T08:28:00Z", "what": "mise à jour 2.8.1", "backup": copies[1]["name"]},
               {"at_utc": "2026-12-05T17:41:00Z", "what": "réglages de la révision 214", "backup": copies[0]["name"]}]
    return {"mode": "pro", "pipelines": pipes, "copies": copies, "journal": journal}


def sauvegarde_chiffree():
    return {"configured": True, "running": False, "keep": 90, "every_h": 24,
            "report": {"backups": [{"at_utc": "2026-12-06T02:00:00Z", "ok": True, "size": 48_000, "local": True, "remote": True, "file": "station-20261206T020000Z.age", "error": None},
                                   {"at_utc": "2026-12-05T02:00:00Z", "ok": True, "size": 47_000, "local": True, "remote": True, "file": "station-20261205T020000Z.age", "error": None}]}}


def enregistrements():
    rec = []
    for cid, _, _, mp in RX:
        jours = [{"day": "20261206", "size": 42_000_000,
                  "files": [{"name": f"{mp}00FRA_R_20263400{h}00_01H_30S_MO.rnx.gz", "size": 21_000_000, "modified_utc": "2026-12-06T09:00:00Z"} for h in ("9", "8")]}]
        rec.append({"pipeline": cid, "index": 0, "kind": "rinex", "label": "RINEX " + cid, "keep_days": 60, "dir": "/var/lib/station/rinex-" + cid,
                    "size": 10_000_000_000, "days": jours, "unavailable": False})
        rec.append({"pipeline": cid, "index": 1, "kind": "rtcm", "label": "fichiers " + cid, "keep_days": 14, "dir": "/var/lib/station/archives-" + cid,
                    "size": 1_870_000_000, "days": [], "unavailable": False})
    return {"partial": False, "recordings": rec}


def apercu():
    rx = RX
    kept = [{"pipeline": cid, "index": 0, "day": "20261206", "reason": "push_pending",
             "unsent": [f"{mp}00FRA_R_20263400{h}00_01H_30S_MO.rnx.gz" for h in ("9", "8")]} for cid, _, _, mp in rx]
    deleted = [{"pipeline": cid, "index": 0, "day": "2026091" + str(k), "bytes": 3_800_000_000 // len(rx), "files": 214 // len(rx) + (214 % len(rx) if k == 0 else 0), "error": None}
               for k, (cid, _, _, _) in enumerate(rx)]
    return {"before_day": "20261007", "bytes": 3_800_000_000, "deleted": deleted, "kept": kept, "preview": True}


def maj():
    return {"entries": [{"file": "20261112T093000Z-pending.json", "kind": "installed", "archived_utc": "2026-11-12T09:31:00Z", "readable": True, "version": "2.8.1",
                         "applied_at_utc": "2026-11-12T09:30:00Z", "reason": None, "origin": "manual", "update_id": None},
                        {"file": "20261021T080000Z-pending.json", "kind": "installed", "archived_utc": "2026-10-21T08:01:00Z", "readable": True, "version": "2.8.0",
                         "applied_at_utc": "2026-10-21T08:00:00Z", "reason": None, "origin": "manual", "update_id": None},
                        {"file": "20261002T070000Z-rollback.json", "kind": "rolled_back", "archived_utc": "2026-10-02T08:00:00Z", "readable": True, "version": "2.7.3",
                         "applied_at_utc": "2026-10-02T07:00:00Z", "reason": "pas de marche saine après 1 h", "origin": "hub", "update_id": 7}],
            "partial": False, "error": None,
            # Offre du hub (ressource « update » de la liaison, contrat 17) et état de la mise à jour : la
            # Station attend l'accord (réglage « jamais », comme la maquette « Rien ne s'installe sans votre
            # accord ») ; préférences de la maquette (canal Stable, jamais, 03:00).
            "offer": {"update_id": 9, "version": "2.9.0", "notes": "Reprise plus rapide après une coupure Internet. Suivi de BeiDou B2b. "
                      "Correctif de sécurité sur l’accès à cette page. Traduction anglaise complète.",
                      "not_before_utc": "2026-12-02T00:00:00Z", "not_after_utc": "2026-12-20T00:00:00Z"},
            "state": {"state": "waiting", "update_id": 9, "version": "2.9.0",
                      "reason": "la 2.9.0 attend votre accord (installation automatique : jamais)"},
            "prefs": {"maj_canal": "stable", "maj_auto": "jamais", "maj_creneau": "03:00", "maj_accord": None},
            "hubs": 1}


def reglages_c(journaux):
    """`GET /api/vigie/settings` (réglages propres au C) avec la durée des journaux de la maquette."""
    return {"code": None, "labels": {}, "historiques": True, "journal_acces": False, "maj_accord": None, "maj_canal": None,
            "maj_auto": "toutes", "maj_creneau": None, "journaux_jours": journaux}


def systeme_os():
    return {"available": True, "pending": {"count": 0, "lists_unix": MAINTENANT // 1000 - 6 * 3600, "packages": [], "error": None},
            "progress": {"phase": "idle", "pct": 0, "action": None, "step": None, "reboot_required": False, "finished_unix": None, "failed_step": None, "log_tail": []}}


def connexions():
    return {"configured": True, "setup_allowed": False, "logged_in": True, "read_protected": False, "forgot_email": False,
            "sessions": [{"id": "s1", "created_utc": "2026-12-06T08:02:00Z", "last_seen_utc": "2026-12-06T09:29:00Z", "peer": "192.0.2.20", "agent": "Firefox (ordinateur)", "current": True},
                         {"id": "s2", "created_utc": "2026-12-01T17:40:00Z", "last_seen_utc": "2026-12-05T18:12:00Z", "peer": "192.0.2.31", "agent": "Safari (téléphone)", "current": False}]}


def jeu(page):
    api = ACC.jeu('normal')
    # Les maquettes « Système » montrent deux alertes (cloche, onglet Diagnostics) : celles du jeu « alerte ».
    api['/api/agents'] = ACC.jeu('alerte')['/api/agents']
    api['/api/monitor'] = monitor()
    api['/api/system'] = SYSTEME
    if page == 'systeme':
        api['/api/monitor/history?minutes=1440&points=96'] = historique()
        api['/api/diagnostics'] = diagnostics()
    elif page == 'systeme-programme':
        api['/api/backup'] = sauvegarde_chiffree()
    elif page == 'systeme-recepteurs':
        api['/api/settings'] = reglages()
        api['/api/receiver/webui'] = {"open": False}
    elif page == 'systeme-maj':
        api['/api/vigie/maj'] = maj()
        api['/api/system/os'] = systeme_os()
    elif page in ('systeme-sauvegardes', 'systeme-sauvegarde-creer'):
        api['/api/settings'] = reglages()
        api['/api/backup'] = sauvegarde_chiffree()
    elif page in ('systeme-disques', 'systeme-place-confirmer'):
        api['/api/diagnostics'] = diagnostics()
        api['/api/records'] = enregistrements()
        api['/api/settings'] = reglages()
        api['/api/vigie/settings'] = reglages_c(30)
        if page == 'systeme-place-confirmer':
            api['/api/records/purge'] = apercu()
    elif page == 'systeme-arret':
        api['/api/diagnostics'] = diagnostics()
        api['/api/login'] = connexions()
    return api


DECISION_D7 = "consigne D7 du chantier (ce qui ne se fait pas ici est éteint ou dit « non disponible », avec la raison)"
NAV_MAQ = {"selecteur": "main > nav.maq", "critere": "C1",
           "raison": "barre « Maquette, autres états » propre aux maquettes (liens entre les états de la fenêtre) : la Station n'a qu'une page",
           "decision": "protocole, version 2 : les aides de navigation des maquettes ne sont pas des éléments de la page"}
ETEINT_HUB = ("le hub décide du micrologiciel des récepteurs (contrat 18) : la Station n'a pas de route pour le faire elle-même ; "
              "la commande est montrée éteinte avec la raison")
ECARTS = {
    'systeme-recepteurs': [{"selecteur": "main section.p.c4:nth-child(2) > div:nth-child(6) > button", "critere": c, "raison": "« Mettre à jour » le micrologiciel : " + ETEINT_HUB,
                            "decision": DECISION_D7} for c in ("C1", "C2")],
    # Finitions : l'outil rapporte la différence sur l'élément parent (« en plus dans la page, sous cet
    # élément ») ; les deux écarts suivants le visent (ils visaient les <option> et le <p>, qui ne
    # couvraient rien : « écart listé qui ne se produit plus »).
    'systeme-maj': [{"selecteur": "main section.p.c5:nth-child(2) > div.fg:nth-child(3)", "critere": "C1",
                     "raison": "champ « Créneau de nuit » : un choix de plus que la maquette, « dès l'ouverture par le hub » (défaut, "
                               "comportement du contrat 17) ; ses deux div.fd n'ont plus le même nombre d'options et ne se regroupent "
                               "plus (« en plus : div.fd ») ; choix réels de la Station pour « Installer automatiquement » : « les "
                               "correctifs (même version x.y) » au lieu de « les correctifs de sécurité » (le hub ne marque pas les "
                               "correctifs de sécurité dans son offre, GET /api/vigie/maj)", "decision": DECISION_D7},
                    {"selecteur": "main section.p.c5:nth-child(2)", "critere": "C1",
                     "raison": "note sous les réglages : ce que font les canaux Stable et Essai et la fenêtre du hub (la maquette ne le dit pas)",
                     "decision": DECISION_D7},
                    {"selecteur": "main section.p.c7:nth-child(1)", "critere": "C1",
                     "raison": "lignes sous les boutons : fenêtre de déploiement fixée par le hub et état réel de la mise à jour "
                               "(« En attente » avec la raison de la Station, GET /api/vigie/maj state) au lieu de la durée inventée de la maquette",
                     "decision": "consigne D6 du chantier"}],
    'systeme-disques': [{"selecteur": "main section.p.c12 > div:nth-child(3) > button:nth-child(1)", "critere": "C2",
                         "raison": "la maquette anglaise garde le mot français « Enregistrer » ; la page dit « Save » (largeur du bouton)",
                         "decision": "texte de la vraie page dans la langue choisie (consigne D6)"}],
}
MARGE = ("marge automatique (margin-left:auto) de la mention à droite du titre : elle suit la longueur du texte, qui est une vraie donnée "
         "et non celle de la maquette (%s)")
ECARTS['systeme-maj'].append({"selecteur": "main section.p.c7:nth-child(1) > div:nth-child(1) > span:nth-child(3)", "critere": "C2",
                              "raison": MARGE % "fin de la fenêtre de déploiement du hub ; le hub ne donne pas de date de publication", "decision": "consigne D6 du chantier"})
ECARTS['systeme-sauvegardes'] = [{"selecteur": "main section.p.c8:nth-child(1) > div:nth-child(1) > span:nth-child(3)", "critere": "C2",
                                  "raison": MARGE % "nombre de copies gardées sur le boîtier ; la Station n'a pas de durée de conservation des copies",
                                  "decision": "consigne D6 du chantier"}]
# ONGLET retiré de toutes les pages (mesure du 17/12 : la coquille commune dessine maintenant la pastille).
PAGES = [('systeme', 'systeme.html', 'systeme.html'), ('systeme-programme', 'systeme-programme.html', 'systeme-programme.html'),
         ('systeme-recepteurs', 'systeme-recepteurs.html', 'systeme-recepteurs.html'), ('systeme-maj', 'systeme-maj.html', 'systeme-maj.html'),
         ('systeme-sauvegardes', 'systeme-sauvegardes.html', 'systeme-sauvegardes.html'),
         ('systeme-disques', 'systeme-disques.html', 'systeme-disques.html'),
         ('systeme-arret', 'systeme-arret.html', 'systeme-arret.html')]


def ecrire(nom, maquette, page, api):
    j = {"page": page, "maquette": maquette, "api": api,
         "noms_propres": {"North roof": "Toit nord", "South mast": "Mât sud", "Test bench": "Banc d'essai"},
         "ecarts": ECARTS.get(nom, [])}
    (ICI / (nom + '.json')).write_text(json.dumps(j, ensure_ascii=False, separators=(',', ':')) + '\n')


if __name__ == '__main__':
    ICI.mkdir(parents=True, exist_ok=True)
    for nom, maquette, page in PAGES:
        ecrire(nom, maquette, page, jeu(nom))

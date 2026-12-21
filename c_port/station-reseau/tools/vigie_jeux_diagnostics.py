#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
"""Jeux de comparaison des pages Diagnostics de la Station (tests/vigie/diagnostics*.json) : réponses
de l'API de la Station qui donnent les valeurs des maquettes (docs/maquettes/station-accueil/vigie/,
generateur/pages.py diagnostics, subpages.py diag_*, complements.py acces, etats_station.py) : mêmes
récepteurs (toit nord, mât sud, banc d'essai), mêmes vérifications, même courbe du hub, mêmes lignes
de journal, même journal des accès, pour le banc scripts/vigie-comparer.cjs (protocole, septième
amendement). Rien de ces jeux n'est servi par la Station : ils la remplacent pendant la mesure
seulement. Les champs suivent les réponses de la Station C (st_diag*, st_api.c, st_vigie.c).

Usage : python3 tools/vigie_jeux_diagnostics.py   (récrit les jeux, avec leurs écarts : ECARTS)."""
import json
import math
from datetime import datetime, timezone
from pathlib import Path

ICI = Path(__file__).resolve().parent.parent / 'tests' / 'vigie'


def ms(h, m, s=0, jour=6):
    """Heure de Paris (UTC+1) du 6/12/2026 (horloge figée du protocole : 10:29) en millisecondes."""
    return int(datetime(2026, 12, jour, h - 1, m, s, tzinfo=timezone.utc).timestamp() * 1000)


def iso(v):
    return datetime.fromtimestamp(v / 1000, tz=timezone.utc).strftime('%Y-%m-%dT%H:%M:%S.') + '%03dZ' % (v % 1000)


MAINTENANT = ms(10, 29, 14)
BILAN = ms(10, 15)
RX = [("toit", "Toit nord", "Septentrio mosaic-X5", "4.14.4", "QVNT"),
      ("mat", "Mât sud", "Unicore UM980", "1.1.4", "QVNS"),
      ("banc", "Banc d'essai", "Quectel LC29H", "1.32", "QVNE")]


def chk(key, level, title, detail, cause=None, check=None, source=None):
    return {"key": key, "level": level, "title": title, "detail": detail, "cause": cause, "check": check or [],
            "since_ms": BILAN if level != "ok" else None, "source": source}


def recepteur(k):
    cid, lab = RX[k][0], RX[k][1]
    cs = []
    if k == 0:
        cs.append(chk("signal", "warning", "Force du signal (C/N0)", "8 satellites sous 35 dB-Hz au sud-ouest depuis 08:52. Les récepteurs 2 et 3 ne voient pas cette baisse.",
                      "un obstacle nouveau devant l'antenne, ou de l'eau ou des feuilles sur l'antenne",
                      ["Regardez s'il y a un obstacle nouveau au sud-ouest de l'antenne du toit nord.",
                       "Essuyez l'antenne si elle est mouillée ou couverte de feuilles.",
                       "Si rien ne change en 24 h, vérifiez le câble d'antenne."]))
    else:
        cs.append(chk("signal", "ok", "Force du signal (C/N0)", "Moyenne de 43 dB-Hz." if k == 1 else "Moyenne de 38 dB-Hz, normal pour ce modèle."))
    cs.append(chk("trames", "ok", "Trames intactes", "Trames reçues sans erreur."))
    cs.append(chk("horloge", "ok", "Heure du récepteur et de la station", "Écart de moins de 1 µs avec le temps GPS."))
    cs.append(chk("antenne", "ok", "Antenne (selon le récepteur)", "À moins de 12 mm de la référence."))
    cs.append(chk("constellations", "ok", "Constellations et satellites", "GLONASS complété par le récepteur 2." if k == 2 else "4 constellations suivies."))
    ev = [{"at_ms": ms(3, 12, 5), "kind": "reconnect", "text": "port rouvert (1 fois depuis le démarrage de la station)"}] if k == 0 else []
    return {"id": cid, "label": "série /dev/ttyACM%d" % k, "usb": None, "checks": cs, "events": ev}


def diagnostics():
    rx = [recepteur(k) for k in range(3)]
    # Dans l'ordre des essais de la Station (st_diag_net.c) : interfaces, passerelle, noms, Internet, heure.
    net = [chk("interfaces", "ok", "Interfaces réseau", "eth0 active 192.0.2.47 ; wwan0 prête (-87 dBm)"),
           chk("route", "ok", "Passerelle (route par défaut)", "par 192.0.2.1 sur eth0, réponse en 2 ms"),
           chk("dns", "ok", "Résolution des noms (DNS)", "Résolution des noms en 8 ms."),
           chk("internet", "warning", "Accès à Internet", "3 coupures brèves en 1 h, réponse en 412 ms au lieu de 40 ms d'habitude.",
               "liaison Wi-Fi faible ou box surchargée",
               ["Si le boîtier est en Wi-Fi, préférez un câble réseau.", "Redémarrez la box si d'autres appareils du site sont lents.",
                "Si cela dure plus d'un jour, prévenez l'équipe du hub."]),
           chk("ntp", "ok", "Horloge (NTP)", "heure synchronisée à 2 ms près")]
    probes = [{"name": "QVNT", "host": "127.0.0.1", "port": 2101, "dns_ms": 8, "dns_error": None, "tcp_ms": 31, "tcp_error": None, "at_ms": BILAN},
              {"name": "secours", "host": "127.0.0.2", "port": 2101, "dns_ms": 9, "dns_error": None, "tcp_ms": 44, "tcp_error": None, "at_ms": BILAN},
              {"name": "QVNS", "host": "127.0.0.1", "port": 2101, "dns_ms": 8, "dns_error": None, "tcp_ms": 33, "tcp_error": None, "at_ms": BILAN}]
    host = [chk("temperature", "ok", "Température du processeur", "46 °C, loin de la limite de 80 °C."),
            chk("power", "ok", "Alimentation", "5,1 V stable, aucune baisse de tension depuis 41 jours."),
            chk("memory", "ok", "Mémoire", "32 % utilisée"),
            chk("kernel", "ok", "Journal du noyau", "aucune erreur notable"),
            chk("disk_space", "ok", "Place sur le disque", "58 Go libres, place pour 61 jours."),
            chk("disk_health", "ok", "Santé des disques (carte SD, eMMC, SSD)", "7 % d’usure estimée, aucune erreur de lecture depuis 41 jours."),
            chk("disk_unmounted", "ok", "Disque détecté mais non monté", "aucun"),
            chk("boots", "ok", "Démarrages de la machine", "en marche depuis 41 jours"),
            chk("capacity", "ok", "Puissance de la machine", "4 cœur(s), aarch64, 3796 Mo de mémoire")]
    return {"at_utc": iso(BILAN), "step_s": 30, "receivers": rx,
            "network": {"checks": net, "probes": probes,
                        "interfaces": [{"name": "eth0", "state": "up", "carrier": True, "addresses": ["192.0.2.47"], "speed_mbps": 1000, "wireless": False, "wifi_quality": None},
                                       {"name": "wwan0", "state": "up", "carrier": True, "addresses": [], "speed_mbps": None, "wireless": False, "wifi_quality": None}],
                        "nameservers": ["192.0.2.1"], "route_v4": {"gateway": "192.0.2.1", "iface": "eth0"}, "route_v6": None,
                        "clock_jumps": [], "outputs": []},
            "host": {"checks": host, "usb": [], "disks": [{"device": "/dev/mmcblk0", "kind": "SD", "model": "SC64G", "size_bytes": 63864569856, "smart": "unknown", "usb": False, "volumes": ["/"]}],
                     "kernel": [], "kernel_source": "dmesg", "boots": [{"id": "a1", "started_ms": MAINTENANT - 41 * 86400000, "last_seen_ms": MAINTENANT, "end": None}],
                     "model": "Raspberry Pi 4 Model B Rev 1.5", "power": {"flags": [], "kernel_last_ms": None, "kernel_undervoltage": 0, "rpi_volt_alarm": None, "throttled": "0x0"},
                     "uptime_s": 41 * 86400 + 3600},
            "access": {"kernel": True, "kernel_error": None, "kernel_source": "dmesg"}}


def hub_historique():
    # Courbe de la maquette (subpages.py, diag_reseau) : vers 40 ms, montée depuis 09:30.
    pts = []
    debut = (MAINTENANT // 300000) * 300000 - 287 * 300000
    for i in range(288):
        t = debut + i * 300000
        v = 40 + 6 * math.sin(i / 9)
        if t >= ms(9, 30):
            v += min(372, (t - ms(9, 30)) / 3600000 * 372)
        pts.append({"t": t, "mean_ms": round(v, 1), "max_ms": round(v * 1.4), "n": 10, "fail": 1 if t >= ms(9, 31) and t < ms(9, 36) else 0})
    return {"points": pts, "rtt_ms": 412.0, "usual_ms": 40.0, "enabled": True, "hours": 24, "step_s": 300}


LOGS = [("10:29:14", "info", "rtcm", "r1: 1077 1097 1127 sent, 412 B"), ("10:29:13", "info", "rtcm", "r2: 1077 1087 1097 1127 sent, 388 B"),
        ("10:29:02", "warn", "hub", "heartbeat rtt 418 ms (threshold 200 ms)"), ("10:28:51", "info", "upload", "QVNT00FRA_R_20263400900 pending (quota)"),
        ("10:15:00", "info", "agents", "check-up: 22 ok, 2 warn, 0 err"), ("09:31:09", "info", "hub", "connection restored (18 s)"),
        ("09:31:07", "warn", "hub", "connection lost, retry in 2 s"), ("08:52:40", "warn", "sky", "r1: 8 sats < 35 dB-Hz, sector 185-265°"),
        ("06:00:00", "info", "agents", "daily check-up: 24 ok"), ("03:18:22", "info", "caster", "QVNT: broadcast restored"),
        ("03:12:05", "error", "net", "gateway 192.0.2.1 unreachable")]


def journaux():
    lignes = []
    for h, lv, mod, txt in reversed(LOGS):  # la Station rend les lignes dans l'ordre (les plus anciennes d'abord)
        hh, mm, ss = (int(x) for x in h.split(':'))
        lignes.append({"at_utc": iso(ms(hh, mm, ss)), "level": lv, "message": txt, "target": "station_core::" + mod})
    return {"available": True, "source": "station", "lines": lignes, "reason": None}


def acces(actif=True):
    e = [{"t": ms(10, 0), "ip": "198.51.100.23", "first_ms": ms(10, 24), "last_ms": ms(10, 26), "requests": 41, "session": True, "relayed": False, "logins": 1, "refused": 0},
         {"t": ms(9, 0), "ip": "198.51.100.23", "first_ms": ms(9, 40), "last_ms": ms(9, 52), "requests": 12, "session": True, "relayed": False, "logins": 0, "refused": 0},
         {"t": ms(8, 0), "ip": "192.0.2.77", "first_ms": ms(8, 1), "last_ms": ms(8, 2), "requests": 2, "session": False, "relayed": False, "logins": 0, "refused": 2},
         {"t": ms(18, 0, jour=5), "ip": "198.51.100.40", "first_ms": ms(18, 35, jour=5), "last_ms": ms(18, 41, jour=5), "requests": 63, "session": True, "relayed": False, "logins": 1, "refused": 0},
         {"t": ms(17, 0, jour=5), "ip": "198.51.100.40", "first_ms": ms(17, 58, jour=5), "last_ms": ms(17, 59, jour=5), "requests": 3, "session": True, "relayed": True, "logins": 1, "refused": 0}]
    return {"enabled": actif, "days": 30, "keep_days": 30, "dropped": 0, "entries": e if actif else []}


def commun():
    rx = RX
    hub = {"state": "ok", "url": "https://127.0.0.1:8443", "metadata_revision": 214, "last_error": None, "next_try_ms": None,
           "update": {"update_id": 9, "rollout_id": 3, "not_before_utc": "2026-12-06T00:00:00Z", "not_after_utc": "2026-12-20T00:00:00Z",
                      "release": {"version": "2.9.0", "notes": "reprise plus rapide après une coupure Internet"}}}
    pipes = [{"id": c, "active_input": 0, "inputs": [{"label": "série", "state": "receiving", "last_error": None}], "outputs": [], "obs": {}, "sky": [], "types": {}} for c, *_ in rx]
    return {
        "/api/status": {"name": "Ferme des Quatre-Vents", "now_ms": MAINTENANT, "uptime_s": 25860, "version": "2.8.1", "health": "ok",
                        "logged_in": True, "pipelines": pipes, "hub": hub, "hubs": [hub]},
        "/api/vigie": {"code": "QVNT", "max_receivers": 4, "receivers": len(rx),
                       "pipelines": [{"id": c, "label": l, "mountpoint": mp, "receiver": {"model": m, "firmware": fw, "serial": None, "antenna": None}} for c, l, m, fw, mp in rx],
                       "host": {"serial": "RTK-0427-QV"}},
        "/api/agents": {"running": True, "step_s": 30, "at_utc": iso(BILAN), "events": [], "fleet": None,
                        # Les deux points « à surveiller » de la maquette (pastille d'alertes de l'en-tête).
                        "diagnoses": [{"level": "warning", "title": "Signal affaibli au sud-ouest", "class": "diag.sky", "since_utc": "2026-12-06T07:52:00Z",
                                       "chains": ["toit"], "cause": "8 satellites sont passés sous 35 dB-Hz dans la même direction",
                                       "actions": ["Regardez s'il y a un obstacle nouveau au sud-ouest de l'antenne du toit nord."]},
                                      {"level": "warning", "title": "Liaison au hub instable", "class": "diag.internet", "since_utc": "2026-12-06T08:31:00Z",
                                       "chains": [], "cause": "3 coupures brèves en 1 h", "actions": ["Si le boîtier est en Wi-Fi, préférez un câble réseau."]}],
                        "agents": [{"id": "signal", "name": "Signal", "role": "satellites et C/N0 par bande", "note": "", "state": "ok", "findings": 0},
                                   {"id": "flux", "name": "Flux", "role": "récepteur, latence, casters et sorties locales", "note": "", "state": "ok", "findings": 0}]},
    }


def api(page, actif=True):
    a = commun()
    d = diagnostics()
    if page in ("diagnostics.html", "diagnostics-recepteurs.html", "diagnostics-machine.html", "diagnostics-reseau.html", "diagnostics-etats-vides.html"):
        a["/api/diagnostics"] = d
    if page == "diagnostics.html":
        a["/api/update"] = {"version": "2.8.1", "pending": None, "rollback": None}
        a["/api/maintenance"] = {"open": False}
    if page in ("diagnostics-reseau.html", "diagnostics-etats-vides.html"):
        a["/api/hub/history"] = hub_historique()
    if page == "diagnostics-journaux.html":
        a["/api/diagnostics/logs?source=station&level=info&q=&n=300"] = journaux()
        a["/api/journal/etats"] = {"entries": [{"at_utc": "2026-12-06T08:31:07+00:00", "level": "warn", "subject": "hub", "title": "Liaison au hub coupée", "cause": "plus de réponse", "todo": "", "reason": "", "from": None, "link": None, "id": "hub-1"},
                                               {"at_utc": "2026-12-06T08:31:09+00:00", "level": "good", "subject": "hub", "title": "Liaison au hub rétablie", "cause": "", "todo": "", "reason": "", "from": None, "link": None, "id": "hub-2"}]}
    if page in ("diagnostics-acces.html", "diagnostics-etats-vides.html"):
        a["/api/vigie/settings"] = {"code": None, "historiques": True, "journal_acces": actif, "labels": {}}
        a["/api/vigie/access?days=30"] = acces(actif)
    if page == "diagnostics-etats-vides.html":
        a["/api/diagnostics/logs?source=station&n=1"] = {"available": True, "source": "station", "lines": journaux()["lines"][-1:], "reason": None}
    return a


DECISION_COQUILLE = ("coquille.js est commune à toutes les pages et réservée par le cadre de ce lot (une ligne par page "
                     "seulement) ; le nombre d'alertes reste dans la cloche de l'en-tête ; à ajouter par l'auteur de la coquille")
META_ACCES = {"selecteur": "main > div.g > section.p.c12 > div:nth-child(1) > span:nth-child(3)", "critere": "C2",
              "raison": "en-tête du journal : « activé · gardé 30 jours » au lieu de « activé depuis le 2 déc. · gardé 182 jours » (la Station garde "
              "ce journal 30 jours et ne note pas le jour d'activation) ; la marge automatique suit la longueur du texte",
              "decision": "donnée réelle d'abord (D6)"}
DECISION_MAQ = "élément propre à la maquette (navigation entre ses états), pas une fonction de la Station"
# Mesure du 17/12/2026 (finitions) : écart qui ne se produit plus, retiré (gel des jeux, finitions 2) : la pastille
# du nombre d'alertes sur l'onglet Diagnostics est maintenant dessinée par la coquille commune.
# Écart C3 de « main > nav.maq » retiré (mesure du 17/12 : il ne se produit plus) ; C1 gardé.
NAV_MAQ = [{"selecteur": "main > nav.maq", "critere": "C1", "raison": "« Maquette, autres états » : liens entre les deux états de la maquette (activé, désactivé) ; "
            "la Station montre l'état réel de son réglage", "decision": DECISION_MAQ}]
ECARTS = {
    'diagnostics-journaux': [
        {"selecteur": "main > div.g > section.p.c12 > div:nth-child(3) > div:nth-child(8), main > div.g > section.p.c12 > div:nth-child(3) > div:nth-child(9)",
         "critere": "C1", "raison": "la maquette montre 09:31:07 (WARN) au-dessus de 09:31:09 (INFO) dans une liste du plus récent au plus ancien ; "
         "la page suit l'heure des lignes, d'où un autre enchaînement des niveaux", "decision": "donnée réelle d'abord (D6) : l'ordre du journal n'est pas changé"},
        {"selecteur": "main > div.ph > div:nth-child(2) > button:nth-child(2)", "critere": "C2",
         "raison": "bouton de téléchargement : « Télécharger le journal » au lieu de « Télécharger (7 jours) » ; la Station donne le journal "
         "choisi (depuis son démarrage, avec les filtres de la page), pas 7 jours : la largeur suit le libellé vrai", "decision": "donnée réelle d'abord (D6)"},
        {"selecteur": "main > div.g > section.p.c12 > div:nth-child(1) > span:nth-child(3)", "critere": "C2",
         "raison": "en-tête du bloc Messages : « 11 sur 11 lignes lues » au lieu de « aujourd'hui, 11 sur 2 418 » (la Station ne donne pas le nombre "
         "total de lignes du jour) ; la marge automatique suit la longueur du texte", "decision": "donnée réelle d'abord (D6)"}],
    'diagnostics-acces-coupe': NAV_MAQ,
    'diagnostics-acces': NAV_MAQ + [META_ACCES],
    'diagnostics-etats-vides': [
        {"selecteur": ", ".join("main > div.cat:nth-child(%d) > section.p:nth-child(2) a.va" % n for n in (4, 8, 10)), "critere": "C1",
         "raison": "états « désactivé » des blocs Tests, Matériel et stockage, Messages : ces mesures ne dépendent d'aucun réglage de la Station ; "
         "la carte le dit (« Ne peut pas être désactivé ») au lieu d'un lien « Activer dans Réglages » vers un réglage qui n'existe pas",
         "decision": "D6 (aucun faux réglage) ; à trancher par le propriétaire s'il veut un réglage pour couper ces bilans"}],
}

JEUX = [
    ("diagnostics", "diagnostics.html", "diagnostics.html", {}),
    ("diagnostics-recepteurs", "diagnostics-recepteurs.html", "diagnostics-recepteurs.html", {}),
    ("diagnostics-reseau", "diagnostics-reseau.html", "diagnostics-reseau.html", {}),
    ("diagnostics-machine", "diagnostics-machine.html", "diagnostics-machine.html", {}),
    ("diagnostics-journaux", "diagnostics-journaux.html", "diagnostics-journaux.html", {}),
    ("diagnostics-acces", "diagnostics-acces.html", "diagnostics-acces.html", {}),
    ("diagnostics-acces-coupe", "diagnostics-acces.html", "diagnostics-acces-coupe.html", {"actif": False}),
    ("diagnostics-etats-vides", "diagnostics-etats-vides.html", "diagnostics-etats-vides.html", {}),
]


def ecrire(nom, page, maquette, opts):
    j = {"page": page, "maquette": maquette, "api": api(page, **opts),
         "noms_propres": {"North roof": "Toit nord", "South mast": "Mât sud", "Test bench": "Banc d'essai"},
         "ecarts": ECARTS.get(nom, [])}
    (ICI / (nom + '.json')).write_text(json.dumps(j, ensure_ascii=False, separators=(',', ':')) + '\n')


if __name__ == '__main__':
    ICI.mkdir(parents=True, exist_ok=True)
    for nom, page, maquette, opts in JEUX:
        ecrire(nom, page, maquette, opts)

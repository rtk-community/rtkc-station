#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2024-2026 Jean-Charles Lavaux
"""Jeux de comparaison des pages Enregistrements de la Station (tests/vigie/enregistrements*.json) :
réponses de l'API de la Station qui donnent les valeurs de la maquette
(docs/maquettes/station-accueil/vigie/, generateur/pages.py : enregistrements) — trois récepteurs
(Toit nord QVNT, Mât sud QVNS, Banc d'essai QVNE), un fichier RINEX par heure, envoi au dépôt
« sauvegarde-ferme », dernier envoi réussi à 10:02, fichier de 09:00 du Mât sud en échec (« quota
dépassé »), celui du Toit nord en attente ; 38 Go utilisés sur 96 Go (RINEX 30 Go, RTCM brut
5,6 Go, le reste 2,4 Go), place pour 61 jours. Heures de la maquette en heure de Paris (UTC+1).
Rien de ces jeux n'est servi par la Station : ils la remplacent pendant la mesure seulement.

Usage : python3 tools/vigie_jeux_enregistrements.py   (récrit les jeux, avec leurs écarts : ECARTS)."""
import json
from datetime import datetime, timedelta, timezone
from pathlib import Path

ICI = Path(__file__).resolve().parent.parent / 'tests' / 'vigie'
MAINTENANT = datetime(2026, 12, 6, 9, 29, 14, tzinfo=timezone.utc)
RX = [("toit", "Toit nord", "QVNT", 17.8e6), ("mat", "Mât sud", "QVNS", 16.1e6), ("banc", "Banc d'essai", "QVNE", 9.4e6)]
PASSES = 30           # jours complets avant aujourd'hui (UTC)
PAR_JOUR = 0.95e9     # octets par jour, toutes sorties : (96 - 38) Go / 0,95 Go = 61 jours
RINEX_TOTAL, RTCM_TOTAL = 30e9, 5.6e9


def nom(mp, t):
    return f"{mp}00FRA_R_{t.strftime('%Y%j%H%M')}_01H_01S_MO.rnx.gz"


def jeu():
    rx = RX
    k = len(rx)
    jour = MAINTENANT.strftime('%Y%m%d')
    recs, push, cfg, pipes, ident = [], [], [], [], []
    # Jours passés : rythme de la maquette, partagé entre RINEX et RTCM brut au prorata des totaux.
    part_rinex = RINEX_TOTAL / (RINEX_TOTAL + RTCM_TOTAL)
    for i, (cid, lab, mp, taille) in enumerate(rx):
        # Aujourd'hui (jour UTC, celui des dossiers de la Station) : de 00:00 UTC à la dernière heure close.
        debut = MAINTENANT.replace(minute=0, second=0)
        heures = [debut - timedelta(hours=h) for h in range(MAINTENANT.hour, 0, -1)]  # 00..08 UTC
        def fichiers(d):
            return sorted(({"modified_utc": (t + timedelta(hours=1, minutes=1)).strftime('%Y-%m-%dT%H:%M:%SZ'), "name": nom(mp, t), "size": int(taille)}
                           for t in heures if t.strftime('%Y%m%d') == d), key=lambda f: f["name"])
        f0 = fichiers(jour)
        jours_r = [{"day": jour, "files": f0, "size": int(taille) * len(f0)}]
        jours_t = []
        for j in range(1, PASSES + 1):
            d = (MAINTENANT - timedelta(days=j)).strftime('%Y%m%d')
            fj = fichiers(d)
            jours_r.append({"day": d, "files": fj, "size": int(PAR_JOUR * part_rinex / k) + int(taille) * len(fj)})
            jours_t.append({"day": d, "files": [], "size": int(PAR_JOUR * (1 - part_rinex) / k)})
        recs.append({"days": jours_t, "dir": f"./archives-{cid}", "index": 0, "keep_days": 30, "kind": "rtcm", "label": f"fichiers archives-{cid}",
                     "pipeline": cid, "size": int(RTCM_TOTAL / k), "unavailable": False})
        recs.append({"days": jours_r, "dir": f"./rinex-{cid}", "index": 1, "keep_days": 60, "kind": "rinex", "label": f"rinex 4.02 horaire rinex-{cid}",
                     "pipeline": cid, "size": int(RINEX_TOTAL / k), "unavailable": False})
        recent = []
        for t in reversed(heures):
            n = nom(mp, t)
            at = (t + timedelta(hours=1, minutes=2)).strftime('%Y-%m-%dT%H:%M:%SZ')
            if t.hour == MAINTENANT.hour - 1 and mp == "QVNT":
                continue  # en attente
            ok = not (t.hour == MAINTENANT.hour - 1 and mp == "QVNS")
            recent.append({"at_utc": at, "error": None if ok else "quota dépassé", "file": n, "state": "sent" if ok else "failed",
                           "to": f"sauvegarde-ferme:rinex/{t.strftime('%Y%m%d')}/{n}"})
        sent = [r for r in recent if r["state"] == "sent"]
        failed = [r for r in recent if r["state"] == "failed"]
        push.append({"index": 1, "journal": "ok", "pipeline": cid, "push": "sauvegarde-ferme:rinex",
                     "report": {"complete": True, "failed": len(failed), "sent": len(sent), "unreadable_lines": 0,
                                "last_ok_utc": sent[0]["at_utc"] if sent else None,
                                "last_failure": {k2: failed[0][k2] for k2 in ("at_utc", "error", "file")} if failed else None,
                                "recent": recent}})
        cfg.append({"id": cid, "input": [{"kind": "serial", "device": f"/dev/ttyACM{i}"}],
                    "output": [{"dir": f"archives-{cid}", "keep_days": 30, "kind": "file"},
                               {"dir": f"rinex-{cid}", "gzip": True, "interval_s": 1.0, "keep_days": 60, "kind": "rinex", "marker": None,
                                "period": "hourly", "push": "sauvegarde-ferme:rinex", "version": "4.02"}]})
        pipes.append({"id": cid, "active_input": 0, "inputs": [{"label": f"série /dev/ttyACM{i}", "state": "receiving", "last_error": None}],
                      "outputs": [], "sky": []})
        ident.append({"id": cid, "label": lab, "mountpoint": mp, "receiver": {"model": None, "firmware": None, "serial": None, "antenna": None}})
    diag = [{"level": "warning", "title": "Signal affaibli au sud-ouest", "class": "diag.sky", "since_utc": "2026-12-06T07:52:00Z", "chains": ["toit"],
             "cause": "", "actions": []},
            {"level": "warning", "title": "Liaison au hub instable", "class": "diag.internet", "since_utc": "2026-12-06T08:31:00Z", "chains": [],
             "cause": "", "actions": []}]
    ms = int(MAINTENANT.timestamp() * 1000)
    return {
        "/api/status": {"name": "Ferme des Quatre-Vents", "now_ms": ms, "uptime_s": 25860, "version": "2.8.1", "health": "ok", "logged_in": True,
                        "pipelines": pipes},
        "/api/vigie": {"code": "QVNT", "max_receivers": 4, "receivers": k,
                       "installed_ms": int(datetime(2026, 11, 12, 10, 0, tzinfo=timezone.utc).timestamp() * 1000), "pipelines": ident,
                       "host": {"serial": "RTK-0427-QV"}},
        "/api/agents": {"diagnoses": diag, "agents": []},
        "/api/records": {"partial": False, "recordings": recs},
        "/api/records/push?limit=500": {"outputs": push, "tail_bytes": 524288},
        "/api/config": {"pipeline": cfg, "station": {"name": "Ferme des Quatre-Vents"}, "version": 1},
        "/api/monitor": {"host": {"disk_path": ".", "disk_total_gb": 96.0, "disk_used_pct": 38 / 96 * 100}},
    }


def e(sel, crit, raison, decision):
    return {"selecteur": sel, "critere": crit, "raison": raison, "decision": decision}


# Mesure du 17/12/2026 (finitions) : écart qui ne se produit plus, retiré (gel des jeux, finitions 2) : la pastille
# du nombre d'alertes sur l'onglet Diagnostics est maintenant dessinée par la coquille commune.
PLACE = e('main div.g > div.p.c12:first-child > div:nth-child(3) > span:nth-child(4)', 'C2',
          "« Place pour N jours » est poussé à droite (margin-left:auto) : sa marge suit la largeur des légendes "
          "d'avant ; la légende « journaux » de la maquette s'écrit « autres fichiers », car la Station ne mesure pas "
          "la place des journaux, seulement le disque occupé moins les enregistrements (margin-left)",
          "D6 et D7 (textes vrais, rien d'inventé)")
COMPTE = e('main div.g > section.p.c8 > div:first-child > span:nth-child(3)', 'C2',
           "compte « N aujourd'hui · K affichés » poussé à droite (margin-left:auto) : la page montre toutes les lignes "
           "de la période choisie (la maquette, un extrait : 9 sur 30), et compte les fichiers du jour UTC, celui des "
           "dossiers de la Station ; le texte n'a pas la même largeur (margin-left)",
           "D6 (valeurs de la Station)")
COMMUNS = [PLACE, COMPTE]
ECARTS = {
    'enregistrements': COMMUNS,
    'enregistrements-r1': COMMUNS, 'enregistrements-r2': COMMUNS, 'enregistrements-r3': COMMUNS,
}


def ecrire(nom_jeu, page, maquette, api):
    j = {"page": page, "maquette": maquette, "api": api,
         "noms_propres": {"North roof": "Toit nord", "South mast": "Mât sud", "Test bench": "Banc d'essai"},
         "ecarts": ECARTS.get(nom_jeu, [])}
    (ICI / (nom_jeu + '.json')).write_text(json.dumps(j, ensure_ascii=False, separators=(',', ':')) + '\n')


if __name__ == '__main__':
    ICI.mkdir(parents=True, exist_ok=True)
    ecrire('enregistrements', 'enregistrements.html', 'enregistrements.html', jeu())
    for r in (1, 2, 3):
        ecrire(f'enregistrements-r{r}', f'enregistrements-r{r}.html', f'enregistrements-r{r}.html', jeu())

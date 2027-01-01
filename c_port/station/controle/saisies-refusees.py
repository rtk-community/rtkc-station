# SPDX-License-Identifier: AGPL-3.0-or-later
"""Montage, utilisateur et dossier d'enregistrement : les saisies que la Station refuse. Rien n'est écrit.
Même espace réseau privé que gestes-proteges.py.
"""
from pathlib import Path
import runpy
import tempfile
import tomllib

O = runpy.run_path(str(Path(__file__).resolve().parent / "gestes-proteges.py"))
appel, service, APPAREIL = (O[k] for k in ("appel", "service", "APPAREIL"))
UN, LOT = "/api/settings/apply", "/api/vigie/settings/apply"
CONFIG = """version = 1
[api]
listen = "0.0.0.0:18080"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:9"
[[pipeline.output]]
kind = "file"
dir = "archives"
"""


def caster(**plus):
    return {"op": "caster_set", "pipeline": "base", "host": "127.0.0.1", "port": 9, "mountpoint": "BON", "password": "x", **plus}


def voisine(**plus):
    return {"op": "neighbor_add", "id": "v", "host": "127.0.0.1", "port": 9, "mountpoint": "BON", "password": "x", **plus}


def local(**plus):
    return {"op": "local_set", "pipeline": "base", "kind": "ntrip_caster", "listen": "127.0.0.1:18099", "mountpoint": "BON",
            "user": "u", "password": "x", **plus}


def enregistrement(dir, **plus):
    return {"op": "recording_set", "pipeline": "base", "kind": "rtcm", "dir": dir, **plus}


def principal():
    O["reseau"]()
    with tempfile.TemporaryDirectory() as temp:
        d = Path(temp)
        (d / "station.toml").write_text(CONFIG)
        refus = {}
        for nom, fait in (("caster", caster), ("voisine", voisine), ("caster local", local)):
            for c in ("\r", "\n", "\t", "\x01", "\x1b", "\x7f", "\u0085"):
                refus[f"{nom}, montage, {c!r}"] = fait(mountpoint=f"BON{c}SUITE")
                refus[f"{nom}, utilisateur, {c!r}"] = fait(user=f"u{c}suite")
            for c in "/ ?#":
                refus[f"{nom}, montage, {c!r}"] = fait(mountpoint=f"BON{c}SUITE")
        internes = ("secrets", "secrets/", "./secrets", "secrets/x", ".//secrets/./x", "receiver", "bin", "historiques", ".", "./",
                    ".cache", str(d), str(d) + "/", str(d / "secrets"), f"{d}/./secrets", f"/{d}//secrets/x", str(d / "bin/x"))
        for dossier in (*internes, "ailleurs/../secrets", "archi\nves"):
            refus[f"dossier {dossier!r}"] = enregistrement(dossier)
            refus[f"dossier {dossier!r}, sortie en place"] = enregistrement(dossier, index=0)
            refus[f"dossier {dossier!r}, RINEX"] = enregistrement(dossier, kind="rinex")
        with service(d):
            avant = (d / "station.toml").read_bytes()
            for nom, change in refus.items():
                for route, corps in ((UN, {"change": change}), (LOT, {"changes": [change]})):
                    r = appel(APPAREIL, route, corps, code=422)[1]
                    assert r["code"] == "settings_refused", (nom, r)
            assert (d / "station.toml").read_bytes() == avant and not list(d.glob("secrets/*"))
        print(len(refus), "saisies refusées, seules et en lot", flush=True)
        # Le dossier RINEX est réservé par le résultat de toute la demande.
        for premiere in (False, True):
            debut = CONFIG.replace('kind = "file"', 'kind = "rinex"') if premiere else CONFIG
            (d / "station.toml").write_text(debut)
            autre = enregistrement("./archives/", kind="rinex")
            requetes = [(UN, {"change": autre}), (LOT, {"changes": [autre]})] if premiere else [
                (LOT, {"changes": [enregistrement("archives", kind="rinex", index=0), autre]})]
            with service(d):
                avant = (d / "station.toml").read_bytes()
                for route, corps in requetes:
                    r = appel(APPAREIL, route, corps, code=422)[1]
                    assert r["code"] == "settings_refused" and "dossier" in r["error"] and "RINEX" in r["error"], r
                    assert (d / "station.toml").read_bytes() == avant
        print("dossier RINEX partagé refusé seul, en lot et dans un lot qui change le format", flush=True)
        # Les saisies ordinaires passent toujours, accents et dossier d'un disque compris.
        for change in (caster(mountpoint="BASE_01-é", user="prénom.nom@exemple"), local(user="équipe"),
                       enregistrement("mes archives/base"), enregistrement("secrets-du-ciel"), enregistrement(str(d / "disque/base")),
                       enregistrement(temp + "-autre")):
            (d / "station.toml").write_text(CONFIG)
            for s in d.glob("secrets/*"):
                s.unlink()
            with service(d) as p:
                appel(APPAREIL, UN, {"change": change}, code=202)
                p.wait(timeout=60)
            sorties = tomllib.loads((d / "station.toml").read_text())["pipeline"][0]["output"]
            assert len(sorties) == 2 and all(sorties[1][k] == change[k] for k in ("mountpoint", "user", "dir") if k in change), sorties
        # Un dossier déjà en place n'enferme personne : la sortie garde son réglage et se modifie.
        (d / "station.toml").write_text(CONFIG.replace('"archives"', '"bin/anciens"'))
        with service(d) as p:
            appel(APPAREIL, UN, {"change": enregistrement("bin/anciens", index=0, keep_days=12)}, code=202)
            p.wait(timeout=60)
        print("saisies ordinaires acceptées, réglage déjà en place gardé", flush=True)


if __name__ == "__main__":
    principal()

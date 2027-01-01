# SPDX-License-Identifier: AGPL-3.0-or-later
"""Un dossier lent ne doit ni figer la Station ni recevoir un réglage après un refus."""
from concurrent.futures import ThreadPoolExecutor
import fcntl
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import tomllib
import time

S = runpy.run_path(str(Path(__file__).with_name("saisies-refusees.py")))
appel, service, appareil = (S[k] for k in ("appel", "service", "APPAREIL"))
un, lot = S["UN"], S["LOT"]
config = S["CONFIG"].replace('kind = "file"', 'kind = "rinex"')


def ajout(nom):
    return S["enregistrement"](nom, kind="rinex")


def principal():
    S["O"]["reseau"]()
    # Même disque simulé que le banc des chaînes. ASan doit être chargé le premier.
    libs = subprocess.run(["ldd", sys.argv[1]], capture_output=True, text=True, check=True).stdout
    asan = [x.split()[2] for x in libs.splitlines() if "libasan" in x]
    with tempfile.TemporaryDirectory() as temp:
        d = Path(temp)
        toml, muet, trace = d / "station.toml", d / "muet", d / "principal"
        toml.write_text(config)
        autre = d / "autre"
        autre.mkdir()
        (d / "archives").mkdir()
        (d / "alias").symlink_to("archives", target_is_directory=True)
        avant = toml.read_bytes()
        with service(d, DISQUE_MUET=str(muet), DISQUE_DOSSIERS=str(autre), DISQUE_PRINCIPAL=str(trace),
                     LD_PRELOAD=":".join(asan + [str(Path(sys.argv[3]).resolve())])) as p:
            with ThreadPoolExecutor(max_workers=1) as fil, muet.open("w") as verrou:
                fcntl.flock(verrou, fcntl.LOCK_EX)
                verrou.write(str(autre) + "\n")
                verrou.flush()
                try:
                    requete = fil.submit(appel, appareil, un, {"change": ajout("autre")}, code=503)
                    assert requete.result(timeout=25)[1]["code"] == "disk_silent"
                    assert not trace.exists(), trace.read_text()
                    assert toml.read_bytes() == avant
                    # Le verrou de station.toml est déjà rendu, bien que le disque attende toujours.
                    appel(appareil, "/api/login", code=200)
                    appel(appareil, lot, {"changes": [ajout("autre")]}, code=503)
                finally:
                    muet.unlink()
            assert toml.read_bytes() == avant
            # Le premier fil peut finir juste après le retour du disque.
            for _ in range(100):
                statut, corps, _ = appel(appareil, lot, {"changes": [ajout("alias")]})
                if statut != 503:
                    break
                time.sleep(.05)
            assert statut == 422 and "RINEX" in corps["error"], (statut, corps)
            assert toml.read_bytes() == avant
            appel(appareil, lot, {"changes": [ajout("autre")]}, code=202)
            p.wait(timeout=60)
        assert not trace.exists(), trace.read_text()
        sorties = tomllib.loads(toml.read_text())["pipeline"][0]["output"]
        assert [x["dir"] for x in sorties] == ["archives", "autre"], sorties
        print("Disque muet, absence d’écriture tardive, alias refusé, dossier distinct accepté.")
        # Avec deux dossiers, reprendre un enregistrement doit encore se faire sans relance.
        with service(d) as p:
            for route in (un, lot):
                for marche in (False, True):
                    changement = {"op": "output_enable", "pipeline": "base", "index": 1, "enabled": marche}
                    corps = {"change": changement} if route == un else {"changes": [changement]}
                    reponse = appel(appareil, route, corps, code=200)[1]
                    assert reponse["applied"] and reponse["restart_in_s"] == 0, reponse
                    sorties = tomllib.loads(toml.read_text())["pipeline"][0]["output"]
                    assert sorties[1].get("enabled", True) is marche and p.poll() is None
        print("Reprise à chaud avec deux dossiers, changement seul puis en lot.")


if __name__ == "__main__":
    principal()

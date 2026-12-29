# SPDX-License-Identifier: AGPL-3.0-or-later
"""Station sans mot de passe mais avec des secrets enregistrés : choisir le premier demande d'en retaper un, ou de
passer par la commande de la machine. Station neuve : comme avant. Dossiers de la 1.0.0-rc.1 et de la 1.0.0-rc.2
compris. Même espace réseau privé et mêmes visiteurs que gestes-proteges.py.
"""
from pathlib import Path
import base64
import json
import re
import runpy
import shutil
import subprocess
import tempfile
import time

ICI = Path(__file__).resolve().parent
O = runpy.run_path(str(ICI / "gestes-proteges.py"))
appel, service, APPAREIL, MDP = (O[k] for k in ("appel", "service", "APPAREIL", "MDP"))
E = runpy.run_path(str(ICI / "adresses-changees.py"))
CHOIX, UN, LOT = "/api/login/setup", "/api/settings/apply", "/api/vigie/settings/apply"
TETE = 'version = 1\n[api]\nlisten = "0.0.0.0:18080"\n%s[[pipeline]]\nid = "base"\n[[pipeline.input]]\nkind = "tcp"\naddress = "127.0.0.1:9"\n'
CASTER = '[[pipeline.output]]\nkind = "ntrip"\nhost = "127.0.0.1"\nport = 9\nmountpoint = "UN"\npassword_file = "secrets/caster-un"\n'
COURRIEL = '[notify]\nemail_to = "a@example.invalid"\nemail_from = "de@example.invalid"\nemail_smtp = "smtp://127.0.0.1:9"\n'
LOCAL = '[[pipeline.output]]\nkind = "ntrip_caster"\nlisten = "127.0.0.1:18098"\nmountpoint = "ICI"\nuser = "x"\npassword_file = "secrets/local"\n'


def dossier(racine, nom, suite="", tete="", **secrets):
    d = racine / nom
    (d / "secrets").mkdir(parents=True, mode=0o700)
    (d / "station.toml").write_text(TETE % tete + suite)
    for k, v in secrets.items():
        p = d / "secrets" / k.replace("_", "-")
        p.write_text(v + "\n")
        p.chmod(0o600)
    return d


def attendues(visiteur=APPAREIL):
    return appel(visiteur, "/api/login", code=200)[1].get("setup_proof")


def entre(cookie):
    assert appel(APPAREIL, "/api/login", cookie=cookie, code=200)[1]["has_session"]


def neuve(racine):
    for nom, suite, secrets in (("neuve", "", {}), ("caster-ouvert", CASTER, {"caster_un": "centipede"}),
                                ("secret-absent", CASTER, {}),
                                # Alertes sans mot de passe : l'état que la Station garde n'est pas un secret.
                                ("courriel-ouvert", COURRIEL, {})):
        d = dossier(racine, nom, suite, **secrets)
        for _ in range(2):
            with service(d):
                assert attendues() is None, (nom, attendues())
        with service(d):
            # Premier réglage sans rien demander, comme avant.
            entre(appel(APPAREIL, CHOIX, {"password": MDP}, code=200)[2])
    d = dossier(racine, "premier-caster")
    with service(d) as p:
        appel(APPAREIL, UN, {"change": E["caster"](password="premier") | {"index": None}}, code=202)
        p.wait(timeout=60)
    with service(d):
        assert [x["kind"] for x in attendues()] == ["caster"]
    print("Station neuve : premier mot de passe et premiers réglages libres", flush=True)


def avec_secrets(racine):
    d = racine / "secrets-en-place"
    d.mkdir()
    E["poser"](d)
    with service(d):
        r = attendues()
        assert {x["kind"] for x in r} == {"caster", "ntfy", "ntfy_token", "webhook", "webhook_token", "email"}, r
        assert {"host": "127.0.0.1", "kind": "caster", "mountpoint": "UN", "typeable": True} in r, r
        assert "essai-" not in json.dumps(r) and "alertes" not in json.dumps(r), r
        assert attendues("10.20.30.4") is None  # hors du réseau local, rien n'est dit
        avant = E["reglages"](d)
        assert appel(APPAREIL, CHOIX, {"password": MDP}, code=403)[1]["code"] == "setup_proof_required"
        assert appel(APPAREIL, CHOIX, {"password": MDP, "proof": ""}, code=403)[1]["code"] == "setup_proof_required"
        assert appel(APPAREIL, CHOIX, {"password": MDP, "proof": "autre"}, code=403)[1]["code"] == "setup_proof_refused"
        appel("10.20.30.4", CHOIX, {"password": MDP, "proof": "essai-caster-un"}, code=403)
        # Aucun secret ajouté, remplacé, déplacé ou retiré en attendant.
        neuf = {"op": "caster_set", "pipeline": "base", "host": "127.0.0.3", "port": 9, "mountpoint": "X", "password": "a-moi"}
        for changes in ([neuf], [E["caster"](password="a-moi")], [{"op": "caster_remove", "pipeline": "base", "index": 0}],
                        [{"op": "notify_remove"}], [E["alertes"](webhook="http://127.0.0.2:9/a-moi", webhook_token="a-moi")],
                        [{"op": "station_name", "name": "Essai"}, neuf],
                        [{"op": "local_set", "pipeline": "base", "kind": "ntrip_caster", "listen": "127.0.0.1:18097",
                          "mountpoint": "X", "user": "u", "password": "a-moi"}],
                        [{"op": "neighbor_add", "id": "v", "host": "127.0.0.3", "mountpoint": "X", "password": "a-moi"}]):
            for route, corps in [(LOT, {"changes": changes})] + ([(UN, {"change": changes[0]})] if len(changes) == 1 else []):
                assert appel(APPAREIL, route, corps, code=401)[1]["code"] == "session_required", changes
        assert E["reglages"](d) == avant
        appel(APPAREIL, CHOIX, {"password": "court", "proof": "essai-caster-un"}, code=422)
        c = appel(APPAREIL, CHOIX, {"password": MDP, "proof": "essai-caster-deux"}, code=200)[2]
        entre(c)
        assert attendues() is None
        assert appel(APPAREIL, CHOIX, {"password": MDP, "proof": "essai-caster-un"}, code=409)[1]["code"] == "login_exists"
    print("secrets en place : l'un d'eux est redemandé, sans dire sa valeur", flush=True)


def reglages_courants(racine):
    """Sans toucher aux secrets, les réglages restent libres tant qu'aucun mot de passe n'est choisi."""
    d = racine / "courants"
    d.mkdir()
    for change in ({"op": "station_name", "name": "Essai"}, E["caster"](name="autre"), E["alertes"](quiet_s=45)):
        E["poser"](d)
        with service(d) as p:
            appel(APPAREIL, UN, {"change": change}, code=202)
            p.wait(timeout=60)
    print("réglages courants : toujours libres sans mot de passe", flush=True)


def choix_des_preuves(racine):
    hub = '[[hub]]\nurl = "http://127.0.0.1:9"\ntoken_file = "secrets/hub"\n'
    cas = {
        # Un mot de passe partagé avec les utilisateurs ne compte que s'il n'y a rien d'autre.
        "local-seul": (LOCAL, {"local": "partage"}, ["local_caster"], "partage", None),
        "local-et-caster": (LOCAL + CASTER, {"local": "partage", "caster_un": "le-vrai"}, ["caster"], "le-vrai", "partage"),
        # Secret que la configuration ne cite plus : une ancienne copie peut encore le reprendre.
        "ancien": ("", {"caster_ancien": "vieux-secret"}, ["old"], "vieux-secret", None),
        "hub": (hub, {"hub": "st1.jeton-essai"}, ["hub"], "st1.jeton-essai", None),
    }
    for nom, (suite, secrets, genres, bon, mauvais) in cas.items():
        d = dossier(racine, nom, suite, **secrets)
        with service(d):
            assert [x["kind"] for x in attendues()] == genres, (nom, attendues())
            if mauvais:
                assert appel(APPAREIL, CHOIX, {"password": MDP, "proof": mauvais}, code=403)[1]["code"] == "setup_proof_refused"
            entre(appel(APPAREIL, CHOIX, {"password": MDP, "proof": bon}, code=200)[2])
    print("preuves : caster local, ancien secret et jeton du hub", flush=True)


def essais_limites(racine):
    d = dossier(racine, "limites", CASTER, caster_un="le-vrai")
    with service(d):
        codes = [appel(f"192.168.50.{70 + k % 3}", CHOIX, {"password": MDP, "proof": f"faux-{k}"})[1]["code"] for k in range(12)]
        assert codes == ["setup_proof_refused"] * 5 + ["login_locked"] * 7, codes
        # L'attente vaut pour toute la Station : changer d'adresse ne redonne pas d'essais, même avec le bon secret.
        r = appel("192.168.50.90", CHOIX, {"password": MDP, "proof": "le-vrai"}, code=429)[1]
        assert r["code"] == "login_locked" and "--reset-password" in r["error"], r
    # Une relance ne redonne aucun essai : ni tout de suite, ni en repartant de zéro.
    for tour in range(2):
        with service(d):
            debut = time.monotonic()
            assert appel("192.168.50.91", CHOIX, {"password": MDP, "proof": "faux"}, code=429)[1]["code"] == "login_locked"
            if tour:
                # Un seul essai par pause ; elle est courte et ne double pas pour les autres appareils.
                while appel("192.168.50.91", CHOIX, {"password": MDP, "proof": "faux"})[0] == 429:
                    assert time.monotonic() - debut < 40
                    time.sleep(1)
                assert time.monotonic() - debut > 20
                r = appel("192.168.50.92", CHOIX, {"password": MDP, "proof": "faux"}, code=429)[1]
                assert int(re.search(r"dans (\d+) s", r["error"])[1]) <= 30, r
                time.sleep(31)
                entre(appel("192.168.50.92", CHOIX, {"password": MDP, "proof": "le-vrai"}, code=200)[2])
                assert not (d / "premier-mot-de-passe.essais").exists()
    d = dossier(racine, "limites-machine", CASTER, caster_un="le-vrai")
    with service(d):
        for k in range(6):
            appel(APPAREIL, CHOIX, {"password": MDP, "proof": f"faux-{k}"})
    mdp = machine(d)
    with service(d):
        entre(appel(APPAREIL, "/api/login", {"password": mdp}, code=200)[2])
    print("essais limités pour toute la Station ; la commande de la machine ouvre toujours", flush=True)


def liaison_gardee(racine):
    """Sans session, retirer un récepteur ne retire pas la liaison au hub qui en dépend ; un autre se retire."""
    hub = '[[hub]]\nurl = "http://127.0.0.1:9"\npipeline = "%s"\ntoken_file = "secrets/hub"\n'
    second = '[[pipeline]]\nid = "deux"\n[[pipeline.input]]\nkind = "tcp"\naddress = "127.0.0.1:10"\n'
    for lie, code in (("base", 401), ("deux", 202)):
        d = dossier(racine, "liaison-" + lie, second + hub % lie, hub="st1.jeton-essai")
        with service(d):
            r = appel(APPAREIL, UN, {"change": {"op": "receiver_remove", "id": "base"}}, code=code)[1]
            assert code == 202 or r["code"] == "session_required", r
            assert ("[[hub]]" in (d / "station.toml").read_text()) and (d / "secrets/hub").exists()
    print("liaison au hub : gardée tant qu'aucune session n'est ouverte", flush=True)


def entete_seul(racine):
    """Un nom et un mot de passe dans l'en-tête, sans session : jamais assez pour une route protégée."""
    P = runpy.run_path(str(ICI / "empreinte.py"))
    d = dossier(racine, "entete")
    (d / "secrets/ui-password").write_text(P["empreinte"]("admin"))
    (d / "secrets/ui-password").chmod(0o600)
    with service(d):
        for mot in ("admin", MDP):
            t = "Basic " + base64.b64encode(f"admin:{mot}".encode()).decode()
            r = appel(APPAREIL, "/api/vigie/restauration/export", {"passwords": True}, Authorization=t, code=401)[1]
            assert r["code"] == "session_required", r
    print("en-tête seul : refusé", flush=True)


def machine(d):
    """rtkc-station --reset-password sans terminal : la commande tire un mot de passe et l'affiche."""
    prefixe = [shutil.which(x) or x if not i else x for i, x in enumerate(O["prefixe"])]  # le PATH est vidé ci-dessous
    p = subprocess.run([*prefixe, O["programme"], "--reset-password", "-c", d / "station.toml"], cwd=d, capture_output=True, text=True,
                       stdin=subprocess.DEVNULL, env={"PATH": "/nonexistent", "HOME": str(d)})
    assert p.returncode == 0, p.stderr[-2000:]
    assert "docker restart" in p.stdout, p.stdout
    return re.search(r"nouveau mot de passe de la station : (\S+)", p.stdout)[1]


def anciennes(racine):
    """Dossiers des versions d'essai : sans mot de passe, ou avec celui d'origine."""
    P = runpy.run_path(str(ICI / "empreinte.py"))
    for nom, origine in (("rc1", False), ("rc2", True)):
        for secrets in ({}, {"caster_un": "le-vrai"}):
            d = dossier(racine, nom + ("-secrets" if secrets else ""), CASTER if secrets else "", **secrets)
            if origine:
                (d / "secrets/ui-password").write_text(P["empreinte"]("admin"))
                (d / "secrets/ui-password").chmod(0o600)
            with service(d):
                j = appel(APPAREIL, "/api/login", code=200)[1]
                assert j["setup_allowed"] and bool(j.get("setup_proof")) is bool(secrets), (nom, j)
                if origine:
                    # Il n'ouvre aucune session et ne prouve rien.
                    assert appel(APPAREIL, "/api/login", {"password": "admin"}, code=409)[1]["code"] == "login_setup_required"
                    r = appel(APPAREIL, UN, {"change": {"op": "ui_password_set", "password": MDP, "current": "admin"}}, code=409)[1]
                    assert r["code"] == "login_setup_required", r
                    r = appel("10.20.30.4", CHOIX, {"password": MDP}, code=403)[1]
                    assert r["code"] == "login_setup_local_only" and "--reset-password" in r["error"], r
                if secrets:
                    appel(APPAREIL, CHOIX, {"password": MDP}, code=403)
                    appel(APPAREIL, CHOIX, {"password": MDP, "proof": "admin"}, code=403)
                corps = {"password": MDP} | ({"proof": "le-vrai"} if secrets else {})
                entre(appel(APPAREIL, CHOIX, corps, code=200)[2])
            d = dossier(racine, nom + "-machine" + ("-secrets" if secrets else ""), CASTER if secrets else "", **secrets)
            mdp = machine(d)
            with service(d):
                entre(appel(APPAREIL, "/api/login", {"password": mdp}, code=200)[2])
    print("1.0.0-rc.1 et 1.0.0-rc.2 : la page et la machine permettent de choisir le mot de passe", flush=True)


if __name__ == "__main__":
    O["reseau"]()
    with tempfile.TemporaryDirectory() as temp:
        for essai in (neuve, avec_secrets, reglages_courants, choix_des_preuves, essais_limites, liaison_gardee, entete_seul, anciennes):
            essai(Path(temp))

# SPDX-License-Identifier: AGPL-3.0-or-later
"""Alertes et adresses des casters, de ntfy et des webhooks : sans mot de passe choisi, un visiteur
local garde les réglages courants, mais ni le courriel des alertes ni l'adresse d'un destinataire dont le secret
est enregistré.

Même espace réseau privé et mêmes visiteurs que gestes-proteges.py, même faux courriel que lien-mot-de-passe.py.
"""
from pathlib import Path
import re
import runpy
import socketserver
import tempfile
import threading
import tomllib

L = runpy.run_path(str(Path(__file__).resolve().parent / "lien-mot-de-passe.py"))
appel, service, PORT, APPAREIL, MDP = (L[k] for k in ("appel", "service", "PORT", "APPAREIL", "MDP"))
AUTRE = "192.168.50.71"
UN, LOT = "/api/settings/apply", "/api/vigie/settings/apply"
SMTP = "smtps://127.0.0.1:9"

CONFIG = """version = 1
[api]
listen = "0.0.0.0:%(port)d"
[notify]
ntfy = "http://127.0.0.1:9/alertes"
ntfy_token_file = "secrets/notify-ntfy"
webhook = "http://127.0.0.1:9/essai"
webhook_token_file = "secrets/notify-webhook"
email_to = "a@example.invalid"
email_from = "de@example.invalid"
email_user = "compte"
email_password_file = "secrets/notify-smtp"
email_smtp = "%(smtp)s"
min_level = "critical"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:9"
[[pipeline.output]]
kind = "ntrip"
host = "127.0.0.1"
port = 9
mountpoint = "UN"
password_file = "secrets/caster-un"
[[pipeline.output]]
kind = "ntrip"
host = "localhost"
port = 9
mountpoint = "DEUX"
tls = true
password_file = "secrets/caster-deux"
[[pipeline]]
id = "autre"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:7"
[[pipeline.output]]
kind = "ntrip"
host = "127.0.0.2"
port = 9
mountpoint = "TROIS"
password_file = "secrets/caster-trois"
"""


def caster(index=0, pipeline="base", **plus):
    fixe = {0: {"host": "127.0.0.1", "mountpoint": "UN"}, 1: {"host": "localhost", "mountpoint": "DEUX", "tls": True}}[index]
    return {"op": "caster_set", "pipeline": pipeline, "index": index, "port": 9, "version": 1, **fixe, **plus}


def alertes(**plus):
    garde = {"keep_" + c: True for c in ("ntfy", "webhook", "email_to", "email_from", "email_user")}
    for c in plus:
        garde.pop("keep_" + c, None)
    return {"op": "notify_set", "min_level": "critical", "email_smtp": SMTP, **garde, **plus}


def adresses():
    return {
        "caster, autre hôte": [caster(host="127.0.0.2", mountpoint="ICI")],
        "caster, autre port": [caster(port=7)],
        "caster, sans chiffrement": [caster(1, tls=False)],
        "caster, mot de passe vide": [caster(port=7, password="")],
        # Retaper le secret du destinataire ne remplace plus la session.
        "caster, autre port, mot de passe retapé": [caster(port=7, password="retape")],
        "webhook, jeton retapé": [alertes(webhook="http://127.0.0.2:9/essai", webhook_token="retape")],
        # Jugé sur la place qu'occupe la sortie au moment du changement, pas sur celle d'avant le lot.
        "caster déplacé dans le même envoi": [{"op": "output_move", "pipeline": "autre", "index": 0, "to": "base"},
                                             {"op": "output_move", "pipeline": "base", "index": 0, "to": "autre"},
                                             caster(pipeline="autre", host="127.0.0.2", mountpoint="ICI")],
        "ntfy": [alertes(ntfy="http://127.0.0.2:9/alertes")],
        "ntfy, jeton vide": [alertes(ntfy="http://127.0.0.2:9/alertes", ntfy_token=" ")],
        "webhook": [alertes(webhook="http://127.0.0.2:9/essai")],
        "alertes retirées puis remises": [{"op": "notify_remove"}, alertes(webhook="http://127.0.0.2:9/essai")],
        "courriel": [alertes(email_to="b@example.invalid")],
        "serveur du courriel": [alertes(email_smtp="smtps://127.0.0.1:7")],
    }


def reglages(d):
    """station.toml, ses copies et les secrets."""
    return {str(p.relative_to(d)): p.read_bytes() for m in ("station.toml*", "secrets/*") for p in d.glob(m)}


def refuses(d, cas):
    avant = reglages(d)
    for nom, changes in cas.items():
        envois = [(LOT, {"changes": changes})] + ([(UN, {"change": changes[0]})] if len(changes) == 1 else [])
        for route, corps in envois:
            r = appel(AUTRE, route, corps, code=401)[1]
            assert r["code"] == "session_required", (nom, route, r)
    assert reglages(d) == avant


def poser(d):
    (d / "secrets").mkdir(mode=0o700, exist_ok=True)
    for nom in ("notify-ntfy", "notify-webhook", "notify-smtp", "caster-un", "caster-deux", "caster-trois"):
        p = d / "secrets" / nom
        p.write_text("essai-" + nom + "\n")
        p.chmod(0o600)
    (d / "station.toml").write_text(CONFIG % {"port": PORT, "smtp": SMTP})


def fait(d, change, visiteur=AUTRE, cookie=None):
    """Changement accepté, seul, sur les réglages de départ ; la configuration obtenue."""
    poser(d)
    with service(d) as p:
        if cookie:
            cookie = appel(visiteur, "/api/login", {"password": MDP}, code=200)[2]
        appel(visiteur, UN, {"change": change}, cookie=cookie, code=202)
        p.wait(timeout=60)
    return tomllib.loads((d / "station.toml").read_text())


def principal():
    global SMTP
    L["O"]["reseau"]()
    faux = socketserver.ThreadingTCPServer(("127.0.0.1", 0), L["Courriel"])
    faux.daemon_threads = True
    threading.Thread(target=faux.serve_forever, daemon=True).start()
    vrai = f"smtp://127.0.0.1:{faux.server_address[1]}"
    with tempfile.TemporaryDirectory() as temp:
        d = Path(temp)
        poser(d)
        with service(d):
            refuses(d, adresses())
        print("sans mot de passe : une adresse changée demande une session", len(adresses()), "cas", flush=True)
        # Le reste des réglages courants ne change pas.
        r = fait(d, caster(mountpoint="NOUVEAU", name="essai"))
        assert r["pipeline"][0]["output"][0]["mountpoint"] == "NOUVEAU", r
        r = fait(d, alertes(quiet_s=45))
        assert r["notify"]["webhook"] == "http://127.0.0.1:9/essai" and r["notify"]["quiet_s"] == 45, r
        assert r["notify"]["email_to"] == "a@example.invalid", r
        print("sans mot de passe : autres réglages acceptés", flush=True)

        # Sans authentification : le faux serveur de courriel n'en demande pas.
        poser(d)
        t = (d / "station.toml").read_text().replace(SMTP, vrai)
        t = re.sub(r"email_user.*\nemail_password_file.*\n", "", t)
        (d / "station.toml").write_text(t)
        with service(d):
            cookie = appel(APPAREIL, "/api/login/setup", {"password": MDP, "proof": "essai-caster-un"}, code=200)[2]
            assert cookie
            SMTP = vrai
            refuses(d, {**adresses(), "alertes, même adresse": [alertes(quiet_s=60)],
                        "alertes retirées": [{"op": "notify_remove"}]})
            jeton = L["liens"](L["demander"](APPAREIL), [f"http://{L['STATION']}:{PORT}", ""])
            assert jeton and L["DESTINATAIRES"] and all("<a@example.invalid>" in x for x in L["DESTINATAIRES"]), L["DESTINATAIRES"]
        print("mot de passe choisi : alertes inchangées, le courriel arrive à l'adresse du propriétaire", flush=True)
        SMTP = "smtps://127.0.0.1:9"
        r = fait(d, caster(port=7), cookie=True)
        assert r["pipeline"][0]["output"][0]["password_file"] == "secrets/caster-un", r
        r = fait(d, caster(port=7, password="retape"), cookie=True)
        o = r["pipeline"][0]["output"][0]
        assert o["port"] == 7 and (d / o["password_file"]).read_text() == "retape\n", r
        r = fait(d, alertes(webhook="http://127.0.0.2:9/essai", webhook_token="retape", quiet_s=45), cookie=True)
        assert r["notify"]["webhook"] == "http://127.0.0.2:9/essai" and r["notify"]["quiet_s"] == 45, r
        r = fait(d, alertes(email_to="b@example.invalid"), cookie=True)
        assert r["notify"]["email_to"] == "b@example.invalid" and "email_password_file" in r["notify"], r
        assert "notify" not in fait(d, {"op": "notify_remove"}, cookie=True)
        print("avec la session : adresses et alertes changées, secrets gardés", flush=True)


if __name__ == "__main__":
    principal()

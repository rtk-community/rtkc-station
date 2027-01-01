#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Envoi des sauvegardes par rclone : les commandes du guide, jouées telles quelles.

    sudo python3 -I deploy/station/test-sauvegarde-rclone.py <rtkc-station> [<rclone>]

Les commandes sont lues dans docs/guides/sauvegarde-station.md. Le vrai rclone et la vraie Station
envoient l'archive vers un dossier de la machine : aucun cloud, aucun réseau.

Chaque cas a sa propre vue des fichiers (`unshare --mount`) : /etc, /var/lib et /usr/local y sont
recouverts en mémoire, /root, /home et /media y sont vides. Le compte rtkc y est créé comme par install.sh.
Rien ne reste sur la machine. Il faut être root ; sinon l'essai échoue, il n'est pas sauté.

La Station est lancée comme par l'unité : compte `User=`, variables `Environment=`, HOME du compte
(posé par systemd), dossiers personnels cachés (`ProtectHome=`), écriture permise dans les seuls
dossiers de `ReadWritePaths=`, y compris ceux que le guide fait ajouter (`ProtectSystem=strict`). Ce n'est pas systemd lui-même, et
c'est `--backup-now`, pas la sauvegarde programmée du service.
"""
import json
import os
import pwd
import re
import shlex
import shutil
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

DEPOT = Path(__file__).resolve().parents[2]
GUIDE = (DEPOT / "docs/guides/sauvegarde-station.md").read_text(encoding="utf-8")
UNITE = (DEPOT / "deploy/station/rtkc-station.service").read_text(encoding="utf-8")
INSTALL = (DEPOT / "deploy/station/install.sh").read_text(encoding="utf-8")  # lu avant tout montage : /home est masqué ensuite
ETAT = "/var/lib/rtkc-station"
AJOUTS = "/etc/systemd/system/rtkc-station.service.d"
CONFIG = "/etc/rtkc-station/station.toml"
NUAGE = f"{ETAT}/nuage"  # à la place du cloud
A_ROOT = "/root/.config/rclone/rclone.conf"
AU_SERVICE = f"{ETAT}/.config/rclone/rclone.conf"
TOML = """version = 1
[station]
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
kind = "tcp_server"
listen = "127.0.0.1:0"
[backup]
remote = "monnuage:rtkc/ma-station"
recipients = ["CLE"]
"""


def bloc(titre, contenu):
    """Le premier bloc de commandes qui porte `contenu`, sous un titre du guide."""
    partie = re.split(r"(?m)^## ", GUIDE.split(f"\n## {titre}", 1)[1])[0]
    for b in re.findall(r"(?ms)^```bash\n(.*?)^```", partie):
        if contenu in b:
            return b
    raise AssertionError(f"guide, § {titre} : aucun bloc de commandes avec « {contenu} »")


def lancer(*argv, **k):
    return subprocess.run(argv, capture_output=True, text=True, timeout=300, **k)


def reussir(*argv, **k):
    p = lancer(*argv, **k)
    assert p.returncode == 0, (argv, p.returncode, p.stdout, p.stderr)
    return p.stdout


def taper(commandes):
    """Ce que tape l'administrateur, depuis son propre compte."""
    return lancer("runuser", "-l", "base", "-c", commandes)


def preparer(station, rclone, m):
    """Machine neuve : compte, dossiers et droits d'install.sh, Station réglée pour envoyer au loin.
    `m` : dossier vide qui reçoit la mémoire de cette vue."""
    reussir("mount", "-t", "tmpfs", "-o", "mode=755", "essai", m)
    programmes = {}
    for nom, source in (("rtkc-station", station), ("rclone", rclone)):
        programmes[nom] = f"{m}/{nom}"
        shutil.copy(source, programmes[nom])
        os.chmod(programmes[nom], 0o755)
    for k, d in enumerate(("/etc", "/var/lib", "/usr/local")):
        os.makedirs(f"{m}/{k}/h")
        os.makedirs(f"{m}/{k}/w")
        reussir("mount", "-t", "overlay", "essai", "-o", f"lowerdir={d},upperdir={m}/{k}/h,workdir={m}/{k}/w", d)
    for d, mode in (("/root", "700"), ("/home", "755"), ("/media", "755")):
        reussir("mount", "-t", "tmpfs", "-o", f"mode={mode}", "essai", d)
    os.makedirs("/usr/local/bin", exist_ok=True)
    for nom, copie in programmes.items():
        if os.path.lexists(f"/usr/local/bin/{nom}"):
            os.unlink(f"/usr/local/bin/{nom}")
        shutil.copy(copie, f"/usr/local/bin/{nom}")
    # Machine neuve : pas de variable imposée à tous les comptes. Celles de GitHub ont XDG_CONFIG_HOME, que rclone suit.
    Path("/etc/environment").write_text("", encoding="utf-8")
    # Pas de systemd dans cette vue : le guide le relance, l'essai lit lui-même ce que le guide a écrit.
    os.makedirs("/usr/local/sbin", exist_ok=True)
    Path("/usr/local/sbin/systemctl").write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
    os.chmod("/usr/local/sbin/systemctl", 0o755)
    # Un nom ou un dossier déjà pris sur cette machine (vue privée : la vraie n'est pas touchée).
    if lancer("id", "rtkc").returncode == 0:
        reussir("userdel", "rtkc")
    shutil.rmtree(ETAT, ignore_errors=True)
    shutil.rmtree("/etc/rtkc-station", ignore_errors=True)
    shutil.rmtree(AJOUTS, ignore_errors=True)
    creation = re.search(r"(?m)^  (useradd .* rtkc)$", INSTALL)
    reussir("bash", "-euc", creation[1], env={**os.environ, "VAR": ETAT})
    reussir("useradd", "--create-home", "--shell", "/bin/bash", "base")
    Path("/etc/sudoers.d").mkdir(exist_ok=True)
    Path("/etc/sudoers.d/essai-base").write_text("base ALL=(ALL) NOPASSWD: ALL\n", encoding="utf-8")
    os.chmod("/etc/sudoers.d/essai-base", 0o440)
    for d, mode in (("/etc/rtkc-station", "0750"), (ETAT, "0750"), ("/etc/rtkc-station/secrets", "0700"), (NUAGE, "0700")):
        reussir("install", "-d", "-m", mode, "-o", "rtkc", "-g", "rtkc", d)
    cle = re.search(r"age1[a-z0-9]+", reussir("rtkc-station", "--backup-keygen", "/root/cle.txt",
                                              env={**os.environ, "PATH": "/usr/local/bin:/usr/sbin:/usr/bin"}))[0]
    Path(CONFIG).write_text(TOML.replace("CLE", cle), encoding="utf-8")
    shutil.chown(CONFIG, "rtkc", "rtkc")


def sauvegarder():
    """La Station, dans les conditions de l'unité. Rend la dernière ligne de son journal."""
    unite = UNITE + "".join(p.read_text(encoding="utf-8") for p in sorted(Path(AJOUTS).glob("*.conf")))
    compte = pwd.getpwnam(re.search(r"(?m)^User=(\S+)$", unite)[1])
    assert re.search(r"(?m)^ProtectHome=yes$", unite) and re.search(r"(?m)^ProtectSystem=strict$", unite)
    env = [f"HOME={compte.pw_dir}", f"USER={compte.pw_name}", "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin"]
    env += re.findall(r"(?m)^Environment=(\S+)$", unite)
    ouverts = []
    for d in " ".join(re.findall(r"(?m)^ReadWritePaths=(.+)$", unite)).split():
        if os.path.isdir(d.removeprefix("-")):
            ouverts.append(d.removeprefix("-"))
        else:
            assert d.startswith("-"), f"{d} absent : systemd refuserait de lancer le service"
    vue = ["set -e", "mount -t tmpfs essai /root", "mount -t tmpfs essai /home"]
    vue += [f"mount --bind {shlex.quote(d)} {shlex.quote(d)}" for d in ouverts]
    vue += [f"mount -o remount,bind,ro {d}" for d in ("/etc", "/var/lib", "/usr/local", "/media", "/")]
    vue += [f"umask {re.search(r'(?m)^UMask=([0-7]+)$', unite)[1]}", 'exec "$@"']
    journal = Path(f"{ETAT}/backups.jsonl")
    avant = len(journal.read_text(encoding="utf-8").splitlines()) if journal.exists() else 0
    p = lancer("unshare", "--mount", "sh", "-c", "\n".join(vue), "sh",
               "setpriv", f"--reuid={compte.pw_uid}", f"--regid={compte.pw_gid}", "--clear-groups", "--no-new-privs",
               "env", "-i", *env, "rtkc-station", "--config", CONFIG, "--backup-now", cwd="/")
    lignes = journal.read_text(encoding="utf-8").splitlines() if journal.exists() else []
    assert len(lignes) == avant + 1, (p.returncode, p.stdout, p.stderr)
    return json.loads(lignes[-1])


def arrivees():
    return sorted(p.name for p in Path(NUAGE).rglob("*") if p.is_file())


def envoyee(r):
    assert r["ok"] is True and r["remote"] is True and r["file"] in arrivees(), (r, arrivees())


def pas_envoyee(r):
    assert r["ok"] is False and r["remote"] is False and "didn't find section" in r["error"], r
    assert arrivees() == [], arrivees()


def au_compte_du_service():
    """Lisible par le compte du service seul : fichier à 0600, sous un dossier fermé aux autres."""
    s = os.lstat(AU_SERVICE)
    assert (pwd.getpwuid(s.st_uid).pw_name, stat.S_IMODE(s.st_mode)) == ("rtkc", 0o600), s
    assert stat.S_IMODE(os.lstat(ETAT).st_mode) & 0o007 == 0


def configurer(commande):
    """`rclone config` du guide, avec les réponses données d'avance : un « cloud » qui est un dossier."""
    p = taper(f"{commande} create monnuage alias remote={NUAGE}")
    assert p.returncode == 0, p.stderr


def commande_du_guide():
    lignes = [x for x in bloc("5.", "rclone config").splitlines() if x.endswith("rclone config")]
    assert len(lignes) == 1, lignes
    return lignes[0]


def cas_guide():
    """Station neuve réglée selon le guide : la sauvegarde part. Puis l'essai du guide, § 6."""
    configurer(commande_du_guide())
    envoyee(sauvegarder())
    au_compte_du_service()
    p = taper(bloc("6.", "--backup-now"))
    assert p.returncode == 0, p.stderr
    lignes = [json.loads(x) for x in Path(f"{ETAT}/backups.jsonl").read_text(encoding="utf-8").splitlines()]
    assert len(lignes) == 2, lignes
    envoyee(lignes[1])
    # Même identifiant : l'essai compte dans les archives gardées par le service.
    assert lignes[0]["file"].rsplit("-", 1)[0] == lignes[1]["file"].rsplit("-", 1)[0], lignes


def cas_reprise():
    """rclone réglé par `sudo rclone config` (ancien guide) : rien ne part ; l'aide du guide répare."""
    configurer("sudo rclone config")
    pas_envoyee(sauvegarder())
    avant = Path(A_ROOT).read_bytes()
    p = taper(bloc("5.", A_ROOT))
    assert p.returncode == 0, p.stderr
    assert Path(AU_SERVICE).read_bytes() == avant == Path(A_ROOT).read_bytes()
    au_compte_du_service()
    envoyee(sauvegarder())
    # Rejouée : refusée, rien de changé.
    assert taper(bloc("5.", A_ROOT)).returncode != 0
    assert Path(AU_SERVICE).read_bytes() == avant


def cas_deja_regle():
    """Le service a déjà sa configuration : l'aide ne l'écrase pas."""
    configurer(f"sudo -u rtkc HOME={ETAT} rclone config")
    configurer("sudo rclone config")
    with open(A_ROOT, "a", encoding="utf-8") as h:
        h.write("\n[autre]\ntype = local\n")
    avant = Path(AU_SERVICE).read_bytes()
    assert taper(bloc("5.", A_ROOT)).returncode != 0
    assert Path(AU_SERVICE).read_bytes() == avant != Path(A_ROOT).read_bytes()
    envoyee(sauvegarder())


def cas_rien_a_reprendre():
    """Rien chez root : l'aide échoue sans laisser de fichier vide, qui bloquerait la suite."""
    assert taper(bloc("5.", A_ROOT)).returncode != 0
    assert not os.path.lexists(AU_SERVICE)


def cas_cle_usb():
    """Clé USB et cloud ensemble, comme dans l'exemple du guide : refusés, puis permis par le § 4."""
    configurer(commande_du_guide())
    dossier = re.search(r'(?m)^dir = "([^"]+)"', GUIDE)[1]
    reussir("install", "-d", "-m", "0700", "-o", "rtkc", "-g", "rtkc", dossier)
    t = Path(CONFIG).read_text(encoding="utf-8")
    Path(CONFIG).write_text(t.replace("[backup]\n", f'[backup]\ndir = "{dossier}"\n'), encoding="utf-8")
    r = sauvegarder()
    assert r["ok"] is False and "Read-only file system" in r["error"] and arrivees() == [], (r, arrivees())
    # La clé seule, sans le dossier : c'est la première commande du guide qui doit le créer.
    shutil.rmtree(dossier)
    # Le guide sépare les cinq commandes. Les jouer dans l’ordre imprimé et
    # vérifier chaque retour, y compris les deux appels à systemctl simulés.
    partie = GUIDE.split("\n## 4.", 1)[1].split("\n## ", 1)[0]
    blocs = re.findall(r"(?ms)^```bash\n(.*?)^```", partie)
    debut = blocs.index(bloc("4.", "sudo install -d"))
    commandes = blocs[debut:debut + 5]
    assert len(commandes) == 5, commandes
    for commande, repere in zip(commandes, ("sudo install -d", "sudo mkdir", "ReadWritePaths",
                                             "systemctl daemon-reload", "systemctl restart")):
        assert repere in commande, commande
        p = taper(commande)
        assert p.returncode == 0, (commande, p.stderr)
    d = os.stat(dossier)
    assert (d.st_uid, d.st_mode & 0o777) == (pwd.getpwnam("rtkc").pw_uid, 0o700), (d.st_uid, oct(d.st_mode))
    r = sauvegarder()
    envoyee(r)
    assert r["local"] is True and r["file"] in os.listdir(dossier), r


CAS = (cas_guide, cas_reprise, cas_deja_regle, cas_rien_a_reprendre, cas_cle_usb)


def main():
    if len(sys.argv) == 5 and sys.argv[1].startswith("cas_"):
        preparer(*sys.argv[2:])
        return globals()[sys.argv[1]]()
    station = os.path.abspath(sys.argv[1])
    rclone = sys.argv[2] if len(sys.argv) > 2 else shutil.which("rclone")
    if os.geteuid() != 0 or not rclone:
        sys.exit("il faut être root et avoir rclone (paquet rclone)")
    echecs = 0
    for cas in CAS:
        with tempfile.TemporaryDirectory(prefix="essai-rclone-", dir="/tmp") as m:
            p = lancer("unshare", "--mount", "--propagation", "private", sys.executable, "-I",
                       os.path.abspath(__file__), cas.__name__, station, os.path.abspath(rclone), m)
        print(f"{'ok   ' if p.returncode == 0 else 'ÉCHEC'} {cas.__name__} : {cas.__doc__.splitlines()[0]}")
        if p.returncode != 0:
            echecs += 1
            print(p.stderr.strip()[-1500:])
    sys.exit(1 if echecs else 0)


if __name__ == "__main__":
    os.umask(0o022)
    main()

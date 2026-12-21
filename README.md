<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Station de RTK Community

**[Français](#français)** · **[English](#english)**

## Français

[English version](#english)

La **Station de RTK Community** est le logiciel d'une base GNSS RTK. Elle tourne sur un
Raspberry Pi, ou sur toute machine Linux avec systemd. Son travail :

- lire le récepteur GNSS ;
- envoyer les corrections (RTCM 3) vers un ou plusieurs casters NTRIP ;
- offrir une page web locale pour la régler et la surveiller.

Elle peut fonctionner seule ou se relier à un hub, par exemple le **Hub de RTK Community**
([`rtk-community/rtkc-hub`](https://github.com/rtk-community/rtkc-hub)).

![Page d'état de la Station : récepteurs, carte du ciel, force du signal, position, liaisons](docs/captures/station-accueil.png)

*Maquette de la page d'état de la Station. Toutes les valeurs sont inventées ; le nom de la base est flouté. L'écran du logiciel peut différer.*

### À qui ça sert

- **À toute personne qui installe une base RTK** chez elle, sur une exploitation, sur un toit de
  mairie ou d'entreprise, et veut une installation simple, réglable depuis un navigateur.
- **À ceux qui ont déjà une base sous RTKBase** et veulent passer à la Station sans tout
  refaire : la Station reprend leur réglage, et on peut revenir en arrière.
- **Aux réseaux de bases** qui veulent suivre leurs Stations et leur proposer des mises à jour
  depuis un hub.

### Deux éditions : Station (mode simple) et Master (mode pro)

Les deux éditions ont le même cœur : même précision, mêmes messages RTCM, même liaison au hub,
mêmes protections. L'installeur demande laquelle installer.

- **Station** (mode simple, recommandée) : c'est celle qui convient à la plupart des bases. Elle
  prend un récepteur par chaîne, plus un second en secours venant d'une autre chaîne, et jusqu'à
  trois casters par récepteur, avec une page simple.
- **Master** (mode pro) : pour des installations d'atelier. Elle ajoute :
  - les entrées de secours, où un second récepteur sur la même antenne prend le relais si le
    premier se tait ;
  - jusqu'à quatre récepteurs par chaîne ;
  - plus de trois casters par récepteur ;
  - une console technique.

  Les entrées de secours s'écrivent à la main dans le fichier de configuration : la page ne les
  propose pas.
- **Dans les deux éditions** : les sorties locales (caster NTRIP local, serveur TCP, port série
  pour une radio), les enregistrements RINEX et RTCM, la reprise de RTKBase, la sauvegarde et les
  mises à jour.
- **Changer d'édition** se fait en une commande, configuration gardée :
  `sudo bash install.sh --edition master` (ou `--edition station`). Les deux éditions sont deux
  programmes, `rtkc-station` et `rtkc-station-master`.

### Ce qu'elle sait faire

- Lire le récepteur en RTCM 3, ou dans le format brut d'un u-blox (UBX) ou d'un Septentrio (SBF),
  qu'elle convertit elle-même.
- Régler un récepteur neuf depuis la page, sans outil du constructeur. Chaque commande est
  montrée avant l'envoi, et rien ne part sans votre accord.
- Envoyer les corrections en NTRIP 1 ou 2, avec TLS si le caster le permet.
- Servir les rovers du site par des sorties locales : caster NTRIP local, serveur TCP, port série.
- Comparer en continu plusieurs récepteurs branchés sur la même antenne, et signaler un récepteur
  lu deux fois, une bande affaiblie ou des satellites manquants.
- Enregistrer les données en RINEX et en RTCM.
- Afficher l'état, la qualité des flux, les réglages, le système et le journal, en français ou en
  anglais, en thème clair ou sombre.
- Se relier à un hub par un code d'appairage, ou par un fichier d'invitation donné par le hub.

### Installation

Pour toute machine Linux 64 bits avec systemd : Raspberry Pi, PC, Debian, Ubuntu,
Raspberry Pi OS, Armbian, Fedora.

```sh
curl -fsSLO <ADRESSE-DE-TÉLÉCHARGEMENT>/install.sh
less install.sh            # le lire avant de le lancer
sudo bash install.sh
```

L'installeur demande l'édition (Station ou Master, voir plus haut) ; l'option
`--edition station` ou `--edition master` évite la question.

Ouvrez ensuite `http://<adresse de la machine>:8080`. L'assistant demande le récepteur, la
position et le caster. Le code d'accès de l'assistant est dans le journal :
`journalctl -u rtkc-station`.

Le script télécharge un seul programme et vérifie son empreinte. Il crée un compte système sans
privilège, les dossiers `/etc/rtkc-station` et `/var/lib/rtkc-station`, un service systemd
durci et un pare-feu (option `--sans-pare-feu` pour s'en passer).

Détails et options : [`INSTALL.md`](INSTALL.md) et
[`docs/station/INSTALLATION.md`](docs/station/INSTALLATION.md).

### Reprendre une installation RTKBase

```sh
sudo bash install.sh --replace-rtkbase
```

1. La Station lit le fichier `settings.conf` de RTKBase et en reprend le port du récepteur, le
   débit, la position de la base, l'antenne, le récepteur et les casters en service.
2. La configuration obtenue est **vérifiée avant** d'arrêter quoi que ce soit. Ce qui ne peut pas
   être repris est signalé.
3. Après votre confirmation, les services de RTKBase sont arrêtés et désactivés, **pas
   désinstallés**.
4. La Station démarre. Si elle ne reçoit pas le récepteur dans les 60 secondes, elle **rend la
   main à RTKBase** toute seule.

Pour revenir à RTKBase à tout moment :

```sh
sudo bash install.sh --rollback
```

Si le récepteur envoie un format que la Station ne lit pas (par exemple le format brut
d'Unicore), la reprise s'arrête et RTKBase reste en service. Il faut d'abord régler le récepteur
en RTCM 3 : voir [`docs/station/INSTALLATION.md`](docs/station/INSTALLATION.md), § 2.

### Sauvegarde

La Station sait faire une **sauvegarde chiffrée** de sa configuration et de ses mots de passe :

- l'archive est chiffrée avec une clé `age` dont vous seul gardez la partie privée ; il n'y a
  jamais de sauvegarde en clair ;
- elle se fait à intervalle réglable, dans un dossier local, vers un stockage distant, ou les
  deux ; les plus anciennes sont effacées au-delà du nombre gardé ;
- la restauration vérifie chaque fichier et écrit dans un dossier neuf : rien n'est écrasé.

Ces actions se font aujourd'hui en ligne de commande (`--backup-keygen`, `--backup-now`,
`--list-backup`, `--restore-backup`) et se règlent dans la section `[backup]` du fichier de
configuration.

### Mises à jour

- **Station seule** : relancez `sudo bash install.sh`. La configuration est gardée.
- **Station reliée à un hub** : le hub propose la mise à jour. La Station vérifie sa signature
  (Ed25519, avec la clé retenue à l'appairage), l'installe à côté de l'ancienne version, puis
  revient d'elle-même à l'ancienne si la nouvelle ne démarre pas bien. Les mises à jour venues
  du hub sont éteintes tant que vous ne les autorisez pas.
- **À la main** : un fichier de mise à jour peut être déposé dans la page de la Station ; sa
  signature est exigée.

### Contenu du dépôt

| Dossier | Contenu |
| --- | --- |
| `c_port/station*`, `c_port/include/station` | la Station, écrite en C23 |
| `c_port/src`, `c_port/engine` | socle commun et moteur GNSS (décodage RTCM, UBX, SBF) |
| [`oracle/`](oracle/README.md), `c_port/oracle-station*` | la version Rust de référence, figée, référence de test, jamais livrée : elle sert à vérifier au bit près que la version C donne les mêmes résultats |
| `deploy/station/` | script d'installation, service systemd, image de conteneur |
| `docs/` | installation, contrat d'API entre la Station et un hub |

### Licence et crédits

- Licence : **GNU Affero General Public License, version 3 ou ultérieure**
  (AGPL-3.0-or-later). Le texte complet est dans [LICENSE](LICENSE).
- Les composants d'autres projets, compilés ou embarqués, sont listés avec leur licence dans
  [`THIRD_PARTY.md`](THIRD_PARTY.md). Les dépendances Rust de la version de référence sont dans
  [`docs/tiers-rust.md`](docs/tiers-rust.md).
- La Station n'embarque aucune donnée de l'IGS (International GNSS Service). Si vous
  l'allumez (éteint par défaut), elle télécharge la dernière version du fichier des antennes
  `igs20.atx` de l'IGS (https://files.igs.org/pub/station/general/igs20.atx, adresse réglable)
  pour la liste des antennes de la page de réglage ; sans ce fichier, le nom de l'antenne se
  saisit à la main. Source : IGS. Citation recommandée par l'IGS :

  > Johnston, G., Riddell, A., Hausler, G. (2017). The International GNSS Service. In: Teunissen,
  > P.J.G., Montenbruck, O. (eds), *Springer Handbook of Global Navigation Satellite Systems*,
  > pp. 967–982. Springer, Cham. https://doi.org/10.1007/978-3-319-42928-1_33

- **Sources fournies avec le paquet.** La licence oblige à offrir le code source correspondant à
  ceux qui installent la Station. Tant que ce dépôt est privé, le paquet est accompagné de ses
  sources (archive du commit).

### Pages du dépôt

| Page | Contenu |
| --- | --- |
| [INSTALL.md](INSTALL.md) | installer la Station, ou la construire et l'essayer depuis les sources |
| [CHANGELOG.md](CHANGELOG.md) | notes de version |
| [SECURITY.md](SECURITY.md) | signaler une faille, réglages sûrs par défaut |
| [CONTRIBUTING.md](CONTRIBUTING.md) | règles des contributions |
| [THIRD_PARTY.md](THIRD_PARTY.md) | composants d'autres projets, compilés ou embarqués |
| [REGLES.md](REGLES.md) | règles de travail du dépôt |
| [EXPORT](EXPORT) | commit d'origine et empreinte de chaque fichier repris du dépôt du hub |

### Aide

- **Documentation** : [`INSTALL.md`](INSTALL.md),
  [`docs/station/INSTALLATION.md`](docs/station/INSTALLATION.md) et
  [`SECURITY.md`](SECURITY.md) (réglages sûrs par défaut).
- **Questions et problèmes** : les issues du dépôt. Écrivez la version, le récepteur, ce que vous
  avez fait, ce que vous avez vu et ce que vous attendiez. Ne mettez jamais de mot de passe, de
  clé ou de jeton dans une issue.
- **Faille de sécurité** : n'ouvrez pas d'issue publique ; voir [`SECURITY.md`](SECURITY.md).
- **Pas de support garanti.** Le logiciel est fourni tel quel, sans garantie, dans les termes de
  la licence. Personne ne s'engage à répondre, ni dans un délai. Une base mal réglée peut envoyer
  de mauvaises corrections aux rovers : vérifiez vos réglages avant la mise en service.

### Voir aussi

- **Hub de RTK Community**, le caster NTRIP et le back-office d'un réseau de bases :
  [`rtk-community/rtkc-hub`](https://github.com/rtk-community/rtkc-hub).

## English

[Version française](#français)

GNSS RTK base station software. It runs on a Raspberry Pi, or on any Linux machine with systemd.
Its job:

- read the GNSS receiver;
- send corrections (RTCM 3) to one or more NTRIP casters;
- offer a local web page to set it up and watch it.

It can work on its own or connect to a hub, for example the **Hub de RTK Community**
([`rtk-community/rtkc-hub`](https://github.com/rtk-community/rtkc-hub)).

![Station status page: receivers, sky map, signal strength, position, links](docs/captures/station-accueil.png)

*Mock-up of the Station status page. All values are made up; the base name is blurred. The software screen may differ.*

### Who it is for

- **Anyone setting up an RTK base** at home, on a farm, on the roof of a town hall or a company,
  who wants a simple installation, set up from a browser.
- **Those who already run a base with RTKBase** and want to move to the Station without starting
  over: the Station takes over their settings, and they can go back.
- **Networks of bases** that want to watch their Stations and offer them updates from a hub.

### Two editions: Station (simple mode) and Master (pro mode)

Both editions share the same core: same accuracy, same RTCM messages, same link to the hub, same
protections. The installer asks which one to install.

- **Station** (simple mode, recommended): the right one for most bases. It takes one receiver per
  chain, plus a second one as backup coming from another chain, and up to three casters per
  receiver, with a simple page.
- **Master** (pro mode): for workshop installations. It adds:
  - backup inputs, where a second receiver on the same antenna takes over if the first one goes
    silent;
  - up to four receivers per chain;
  - more than three casters per receiver;
  - a technical console.

  Backup inputs are written by hand in the configuration file: the page does not offer them.
- **In both editions**: local outputs (local NTRIP caster, TCP server, serial port for a radio),
  RINEX and RTCM recordings, RTKBase takeover, backup and updates.
- **Switching edition** takes one command and keeps the configuration:
  `sudo bash install.sh --edition master` (or `--edition station`). The two editions are two
  programs, `rtkc-station` and `rtkc-station-master`.

### What it can do

- Read the receiver in RTCM 3, or in the raw format of a u-blox (UBX) or a Septentrio (SBF), which
  it converts by itself.
- Set up a new receiver from the page, without the manufacturer's tool. Each command is shown
  before it is sent, and nothing is sent without your consent.
- Send corrections with NTRIP 1 or 2, with TLS if the caster allows it.
- Serve on-site rovers through local outputs: local NTRIP caster, TCP server, serial port.
- Continuously compare several receivers connected to the same antenna, and report a receiver
  read twice, a weakened band or missing satellites.
- Record data in RINEX and RTCM.
- Show status, stream quality, settings, system and log, in French or English, in a light or dark
  theme.
- Connect to a hub with a pairing code, or with an invitation file given by the hub.

### Installation

For any 64-bit Linux machine with systemd: Raspberry Pi, PC, Debian, Ubuntu, Raspberry Pi OS,
Armbian, Fedora.

```sh
curl -fsSLO <DOWNLOAD-ADDRESS>/install.sh
less install.sh            # read it before running it
sudo bash install.sh
```

The installer asks for the edition (Station or Master, see above); the option
`--edition station` or `--edition master` skips the question.

Then open `http://<machine address>:8080`. The wizard asks for the receiver, the position and
the caster. The wizard access code is in the log: `journalctl -u rtkc-station`.

The script downloads a single program and checks its hash. It creates an unprivileged system
account, the `/etc/rtkc-station` and `/var/lib/rtkc-station` folders, a hardened systemd
service and a firewall (option `--sans-pare-feu` to skip it).

Details and options: [`INSTALL.md`](INSTALL.md) and
[`docs/station/INSTALLATION.md`](docs/station/INSTALLATION.md) (in French).

### Taking over an RTKBase installation

```sh
sudo bash install.sh --replace-rtkbase
```

1. The Station reads RTKBase's `settings.conf` file and takes over the receiver port, the baud
   rate, the base position, the antenna, the receiver and the casters in service.
2. The resulting configuration is **checked before** anything is stopped. What cannot be taken
   over is reported.
3. After your confirmation, the RTKBase services are stopped and disabled, **not uninstalled**.
4. The Station starts. If it does not receive the receiver within 60 seconds, it **hands back to
   RTKBase** by itself.

To go back to RTKBase at any time:

```sh
sudo bash install.sh --rollback
```

If the receiver sends a format the Station does not read (for example Unicore's raw format), the
takeover stops and RTKBase stays in service. The receiver must first be set to RTCM 3: see
[`docs/station/INSTALLATION.md`](docs/station/INSTALLATION.md), § 2 (in French).

### Backup

The Station can make an **encrypted backup** of its configuration and passwords:

- the archive is encrypted with an `age` key whose private part only you keep; there is never a
  backup in clear text;
- it runs at a set interval, to a local folder, to remote storage, or both; the oldest ones are
  deleted beyond the number kept;
- restoring checks each file and writes to a new folder: nothing is overwritten.

These actions are done today from the command line (`--backup-keygen`, `--backup-now`,
`--list-backup`, `--restore-backup`) and set in the `[backup]` section of the configuration file.

### Updates

- **Standalone Station**: run `sudo bash install.sh` again. The configuration is kept.
- **Station connected to a hub**: the hub offers the update. The Station checks its signature
  (Ed25519, with the key remembered at pairing), installs it next to the old version, then goes
  back to the old one by itself if the new one does not start properly. Updates from the hub are
  off until you allow them.
- **By hand**: an update file can be dropped in the Station page; its signature is required.

### Repository content

| Folder | Content |
| --- | --- |
| `c_port/station*`, `c_port/include/station` | the Station, written in C23 |
| `c_port/src`, `c_port/engine` | shared base and GNSS engine (RTCM, UBX, SBF decoding) |
| [`oracle/`](oracle/README.md), `c_port/oracle-station*` | the frozen Rust reference version, test reference, never shipped: it is used to check bit for bit that the C version gives the same results |
| `deploy/station/` | installation script, systemd service, container image |
| `docs/` | installation, API contract between the Station and a hub |

### License and credits

- License: **GNU Affero General Public License, version 3 or later** (AGPL-3.0-or-later). The full
  text is in [LICENSE](LICENSE).
- Components from other projects, compiled or built in, are listed with their license in
  [`THIRD_PARTY.md`](THIRD_PARTY.md). The Rust dependencies of the reference version are in
  [`docs/tiers-rust.md`](docs/tiers-rust.md).
- The antenna list of the settings page is an extract of the IGS (International GNSS Service) file
  `igs20.atx`. Citation recommended by the IGS:

  > Johnston, G., Riddell, A., Hausler, G. (2017). The International GNSS Service. In: Teunissen,
  > P.J.G., Montenbruck, O. (eds), *Springer Handbook of Global Navigation Satellite Systems*,
  > pp. 967–982. Springer, Cham. https://doi.org/10.1007/978-3-319-42928-1_33

- **Sources shipped with the package.** The license requires offering the corresponding source
  code to those who install the Station. While this repository is private, the package comes with
  its sources (archive of the commit).

### Repository pages

| Page | Content |
| --- | --- |
| [INSTALL.md](INSTALL.md) | install the Station, or build and test it from source |
| [CHANGELOG.md](CHANGELOG.md) | release notes (in French) |
| [SECURITY.md](SECURITY.md) | reporting a vulnerability, safe default settings |
| [CONTRIBUTING.md](CONTRIBUTING.md) | contribution rules |
| [THIRD_PARTY.md](THIRD_PARTY.md) | components from other projects, compiled or built in |
| [REGLES.md](REGLES.md) | working rules of the repository (in French) |
| [EXPORT](EXPORT) | origin commit and hash of each file taken from the hub repository |

### Help

- **Documentation**: [`INSTALL.md`](INSTALL.md),
  [`docs/station/INSTALLATION.md`](docs/station/INSTALLATION.md) (in French) and
  [`SECURITY.md`](SECURITY.md) (safe default settings).
- **Questions and problems**: the repository issues. Give the version, the receiver, what you did,
  what you saw and what you expected. Never put a password, a key or a token in an issue.
- **Security vulnerability**: do not open a public issue; see [`SECURITY.md`](SECURITY.md).
- **No guaranteed support.** The software is provided as is, without warranty, under the terms of
  the license. Nobody commits to answering, nor within any time. A badly set up base can send wrong
  corrections to rovers: check your settings before putting it into service.

### See also

- **Hub de RTK Community**, the NTRIP caster and back-office of a network of bases:
  [`rtk-community/rtkc-hub`](https://github.com/rtk-community/rtkc-hub).

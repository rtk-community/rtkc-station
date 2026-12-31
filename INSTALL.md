<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Installer la Station / Installing the Station

**[Français](#français)** · **[English](#english)**

## Français

[English version](#english)

### Installation

Il n'y a qu'une Station : un seul programme, toutes les fonctions d'origine, un récepteur au départ.

Pour toute machine Linux avec systemd (Raspberry Pi 64 ou 32 bits, sauf Pi 1, Zero et Zero W, PC, Debian, Ubuntu, Raspberry Pi
OS, Armbian, Fedora). Sans systemd : une image de conteneur est prévue
([`deploy/station/conteneur/`](deploy/station/conteneur/)).

```sh
curl -fsSLO https://github.com/rtk-community/rtkc-station/raw/v1.0.0-rc.2/deploy/station/install.sh
less install.sh            # le lire avant de le lancer
sudo bash install.sh --version 1.0.0-rc.2
```

La première ligne prend `install.sh` dans le dépôt, à l'étiquette de la version installée : chaque
version a son script. Il n'est pas parmi les fichiers à télécharger d'une version. Il télécharge
ensuite le programme depuis la page des publications (« Releases ») de ce dépôt,
<https://github.com/rtk-community/rtkc-station/releases> (autre source possible : variable
`RTKC_RELEASES_URL`). Il n'y a pas encore de version définitive : sans `--version`, le script ne
trouve rien ; c'est pourquoi la commande donne le numéro de la version candidate.

Depuis un appareil du même réseau, ouvrez `http://<adresse de la machine>:8080`.
Avec la **1.0.0-rc.2** installée ci-dessus, l'assistant demande un code. Le script l'affiche
à la fin et vous pouvez le retrouver avec `sudo journalctl -u rtkc-station`.

La version de développement ouvre directement l'Accueil, même sans récepteur. Branchez
un récepteur USB ou choisissez « J'ai déjà un fichier de réglages ». La Station peut ajouter
le premier récepteur et enregistrer ses mesures. Vous décidez de la position et de la diffusion.
Sur un réseau local de confiance, l'accès direct est libre par défaut. Dans Système › Machine,
vous pouvez choisir un mot de passe pour l'accès à distance et l'exiger aussi en local.

Le script télécharge le programme, un fichier statique, et vérifie son empreinte SHA-256. Il
crée le compte système `rtkc`, les dossiers `/etc/rtkc-station` et
`/var/lib/rtkc-station`, et un service systemd durci. Il pose aussi un pare-feu de la machine : son
outil est livré dans le paquet signé, jamais téléchargé à part (la 1.0.0-rc.2, elle, le télécharge
encore et vérifie son empreinte). S'il manque ou s'il est différent, l'installation s'arrête avant
de toucher au système.

| Option | Effet |
| --- | --- |
| `--version X.Y.Z` | une version précise, candidate comprise (`X.Y.Z-rc.N`) ; défaut : la dernière version définitive |
| `--verifier <archive>` | vérifie seulement un paquet publié déjà téléchargé (signature, puis empreinte) ; rien n'est installé |
| `--binary <fichier>` | hors ligne : programme copié sur la machine (ni signature ni empreinte vérifiées) |
| `--listen <ip:port>` | adresse de l'interface (défaut `0.0.0.0:8080`) |
| `--sans-pare-feu` | ne pose pas le pare-feu |
| `--yes` | sans question |
| `--rollback` | revenir au logiciel de base remplacé |
| `--uninstall`, `--uninstall --purge` | désinstaller (configuration gardée, ou tout effacé) |

Mise à jour d'une Station seule : relancer les commandes ci-dessus avec le nouveau numéro aux deux
endroits (adresse du script et `--version`), sans `--replace-rtkbase` ; la configuration est
gardée. Redonner les options propres à la machine (`--sans-pare-feu`). Station installée à côté
d'une ancienne installation : ajouter aussi `--sans-reprise`. Le bouton de la page ne met pas à jour
l'outil du pare-feu : si votre Station a un pare-feu, passez une fois par ces commandes.
Détails : [`docs/station/INSTALLATION.md`](docs/station/INSTALLATION.md).

**Carte microSD prête à l'emploi** (Raspberry Pi, Orange Pi Zero 3) : [`docs/images.md`](docs/images.md),
à l'essai. L'option `--image` du script ne sert qu'à construire cette image.

**Bibliothèques.** Le paquet est construit contre libc (musl), libevent 2.1, OpenSSL 3 et zlib,
liées en statique : rien à installer sur la machine. Leurs licences, et celle du code réécrit
d'après un autre projet ([`THIRD_PARTY.md`](THIRD_PARTY.md)), sont dans le dossier `licences/` du
paquet (à partir de la 1.0.0-rc.2).

### Construire et essayer depuis les sources

Prérequis (Ubuntu 24.04) : gcc-14, clang-18, valgrind, python3 (avec `python3-cryptography`),
libevent 2.1, OpenSSL 3, zlib (paquets `-dev`), et Rust à la version fixée par
[`rust-toolchain.toml`](rust-toolchain.toml) (rustup l'installe seul).

```sh
cargo fetch --locked --manifest-path oracle/Cargo.toml   # une fois : dépendances de la référence Rust
for o in c_port/oracle-station*/; do cargo fetch --locked --manifest-path "$o/Cargo.toml"; done
make -C c_port                             # toute la Station C
make -C c_port test                        # oracles -> corpus -> comparaison, puis bancs (127.0.0.1)
make -C c_port normes asan valgrind fuzz   # preuves complètes
(cd oracle && cargo test --locked --workspace)   # essais de la Station Rust de référence
```

Les essais ne se connectent à rien d'extérieur : faux hub, faux récepteurs et faux casters sur
127.0.0.1, dans un espace réseau privé (`unshare -rn`). La CI du dépôt
([`.github/workflows/station.yml`](.github/workflows/station.yml)) lance les mêmes commandes.

Le paquet de la Station (programme statique pour `aarch64`, `armv7` et `x86_64`) se construit
avec [`c_port/station-paquet/construire.sh`](c_port/station-paquet/construire.sh).

## English

[Version française](#français)

### Installation

There is one Station: a single program, every feature from the start, one receiver to begin with.

For any Linux machine with systemd (Raspberry Pi 64 or 32 bit, except Pi 1, Zero and Zero W, PC, Debian, Ubuntu, Raspberry Pi
OS, Armbian, Fedora). Without systemd: a container image is provided ([`deploy/station/conteneur/`](deploy/station/conteneur/)).

```sh
curl -fsSLO https://github.com/rtk-community/rtkc-station/raw/v1.0.0-rc.2/deploy/station/install.sh
less install.sh            # read it before running it
sudo bash install.sh --version 1.0.0-rc.2
```

The first line takes `install.sh` from the repository, at the tag of the version being installed: each version
has its own script. It is not among the downloadable files of a release. It then downloads the
program from the releases page of this repository,
<https://github.com/rtk-community/rtkc-station/releases> (another source can be set with the
`RTKC_RELEASES_URL` variable). There is no final release yet: without `--version` the script finds
nothing, which is why the command gives the release candidate's number.

Open `http://<machine address>:8080` on the same network. **1.0.0-rc.2**, installed by the
command above, uses a wizard. Its code appears at the end of the installation and in the
journal (`sudo journalctl -u rtkc-station`).

The development version opens Home even without a receiver. Plug in a USB receiver or
restore a settings file. The Station can add the first receiver and record observations.
You choose the position and where to send corrections. Direct access on a trusted local
network is open by default. In System › Machine you can set a password for remote access
and also require it on your local network.

The script downloads the program, a static file, and checks its SHA-256 hash. It creates the
`rtkc` system account, the `/etc/rtkc-station` and `/var/lib/rtkc-station` folders,
and a hardened systemd service. It also sets up a firewall on the machine: its tool ships in
the signed package and is never downloaded separately (1.0.0-rc.2 still downloads it and checks its
hash). If it is missing or different, the installation stops before touching the system.

| Option | Effect |
| --- | --- |
| `--version X.Y.Z` | a specific version, release candidates included (`X.Y.Z-rc.N`); default: the latest final release |
| `--verifier <archive>` | only checks an already downloaded published package (signature, then checksum); nothing is installed |
| `--binary <file>` | offline: program copied onto the machine (neither signature nor checksum is checked) |
| `--listen <ip:port>` | interface address (default `0.0.0.0:8080`) |
| `--sans-pare-feu` | does not set up the firewall |
| `--yes` | no questions |
| `--rollback` | go back to the base station software that was replaced |
| `--uninstall`, `--uninstall --purge` | uninstall (configuration kept, or everything erased) |

Updating a standalone Station: run the commands above again with the new number in both places (script
address and `--version`), without `--replace-rtkbase`; the configuration is
kept. Give the options specific to the machine again (`--sans-pare-feu`). If the Station was
installed next to an older installation, also add `--sans-reprise`. The update button on the page does
not update the firewall tool: if your Station has a firewall, run these commands once.
Details: [`docs/station/INSTALLATION.md`](docs/station/INSTALLATION.md) (in French).

**Libraries.** The package is built against libc (musl), libevent 2.1, OpenSSL 3 and zlib,
statically linked: nothing to install on the machine. Their licenses, and the one of the code
rewritten from another project ([`THIRD_PARTY.md`](THIRD_PARTY.md), in French), are in the `licences/` folder of
the package (from 1.0.0-rc.2 on).

### Building and testing from source

Requirements (Ubuntu 24.04): gcc-14, clang-18, valgrind, python3 (with `python3-cryptography`),
libevent 2.1, OpenSSL 3, zlib (`-dev` packages), and Rust at the version set by
[`rust-toolchain.toml`](rust-toolchain.toml) (rustup installs it by itself).

```sh
cargo fetch --locked --manifest-path oracle/Cargo.toml   # once: dependencies of the Rust reference
for o in c_port/oracle-station*/; do cargo fetch --locked --manifest-path "$o/Cargo.toml"; done
make -C c_port                             # the whole C Station
make -C c_port test                        # oracles -> corpus -> comparison, then test benches (127.0.0.1)
make -C c_port normes asan valgrind fuzz   # full proofs
(cd oracle && cargo test --locked --workspace)   # tests of the Rust reference Station
```

Tests connect to nothing outside: fake hub, fake receivers and fake casters on 127.0.0.1, in a
private network namespace (`unshare -rn`). The repository CI
([`.github/workflows/station.yml`](.github/workflows/station.yml)) runs the same commands.

The Station package (static program for `aarch64`, `armv7` and `x86_64`) is built with
[`c_port/station-paquet/construire.sh`](c_port/station-paquet/construire.sh).

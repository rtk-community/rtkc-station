<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Installer la Station / Installing the Station

**[Français](#français)** · **[English](#english)**

## Français

[English version](#english)

### Installation

Pour toute machine Linux avec systemd (Raspberry Pi 64 ou 32 bits, PC, Debian, Ubuntu, Raspberry Pi
OS, Armbian, Fedora). Sans systemd : une image de conteneur est prévue
([`deploy/station/conteneur/`](deploy/station/conteneur/)).

```sh
curl -fsSLO <ADRESSE-DE-TÉLÉCHARGEMENT>/install.sh
less install.sh            # le lire avant de le lancer
sudo bash install.sh
```

`<ADRESSE-DE-TÉLÉCHARGEMENT>` : la page des publications (« Releases ») de ce dépôt. Elle sera
donnée ici avec la première version publiée ; d'ici là, prenez `deploy/station/install.sh` dans le
dépôt. Le script du dépôt vise encore une ancienne adresse, gardée par défaut pour le
moment : la nouvelle source arrivera d'abord en option.

Ensuite, ouvrir `http://<adresse de la machine>:8080` : l'assistant demande le récepteur, la
position et le caster. Le code d'accès de l'assistant est dans `journalctl -u rtkc-station`.

Le script télécharge un seul fichier, un programme statique, et vérifie son empreinte SHA-256. Il
crée le compte système `rtkc`, les dossiers `/etc/rtkc-station` et
`/var/lib/rtkc-station`, et un service systemd durci. Il pose aussi un pare-feu de la machine.

| Option | Effet |
| --- | --- |
| `--version X.Y.Z` | une version précise (défaut : la dernière) |
| `--binary <fichier>` | hors ligne : programme copié sur la machine |
| `--listen <ip:port>` | adresse de l'interface (défaut `0.0.0.0:8080`) |
| `--sans-pare-feu` | ne pose pas le pare-feu |
| `--yes` | sans question |
| `--rollback` | revenir au logiciel de base remplacé |
| `--uninstall`, `--uninstall --purge` | désinstaller (configuration gardée, ou tout effacé) |

Mise à jour d'une Station seule : relancer `sudo bash install.sh` ; la configuration est gardée.
Détails : [`docs/station/INSTALLATION.md`](docs/station/INSTALLATION.md).

**Bibliothèques.** Le paquet est construit contre libc (musl), libevent 2.1, OpenSSL 3, jansson et
zlib, liées en statique : rien à installer sur la machine.

### Construire et essayer depuis les sources

Prérequis (Ubuntu 24.04) : gcc-14, clang-18, valgrind, python3 (avec `python3-cryptography`),
libevent 2.1, OpenSSL 3, jansson, zlib (paquets `-dev`), et Rust à la version fixée par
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

For any Linux machine with systemd (Raspberry Pi 64 or 32 bit, PC, Debian, Ubuntu, Raspberry Pi
OS, Armbian, Fedora). Without systemd: a container image is provided ([`deploy/station/conteneur/`](deploy/station/conteneur/)).

```sh
curl -fsSLO <DOWNLOAD-ADDRESS>/install.sh
less install.sh            # read it before running it
sudo bash install.sh
```

`<DOWNLOAD-ADDRESS>`: the releases page of this repository. It will be given here with the first
published version; until then, take `deploy/station/install.sh` from the repository. The script in
the repository still points to an old address, kept by default for now: the new
source will first come as an option.

Then open `http://<machine address>:8080`: the wizard asks for the receiver, the position and the
caster. The wizard access code is in `journalctl -u rtkc-station`.

The script downloads a single file, a static program, and checks its SHA-256 hash. It creates the
`rtkc` system account, the `/etc/rtkc-station` and `/var/lib/rtkc-station` folders,
and a hardened systemd service. It also sets up a firewall on the machine.

| Option | Effect |
| --- | --- |
| `--version X.Y.Z` | a specific version (default: the latest) |
| `--binary <file>` | offline: program copied onto the machine |
| `--listen <ip:port>` | interface address (default `0.0.0.0:8080`) |
| `--sans-pare-feu` | does not set up the firewall |
| `--yes` | no questions |
| `--rollback` | go back to the base station software that was replaced |
| `--uninstall`, `--uninstall --purge` | uninstall (configuration kept, or everything erased) |

Updating a standalone Station: run `sudo bash install.sh` again; the configuration is kept.
Details: [`docs/station/INSTALLATION.md`](docs/station/INSTALLATION.md) (in French).

**Libraries.** The package is built against libc (musl), libevent 2.1, OpenSSL 3, jansson and
zlib, statically linked: nothing to install on the machine.

### Building and testing from source

Requirements (Ubuntu 24.04): gcc-14, clang-18, valgrind, python3 (with `python3-cryptography`),
libevent 2.1, OpenSSL 3, jansson, zlib (`-dev` packages), and Rust at the version set by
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

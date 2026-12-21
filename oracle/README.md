<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# `oracle/` : Station Rust de référence — référence de test, jamais livrée

Ce dossier contient la **Station Rust de référence** : ses crates (`crates/`), son espace de
travail Cargo (`Cargo.toml`, `Cargo.lock`) et la grille RAF20 de l'IGN lue par un de ses essais
(`espace-rover/releve/data/`). Elle est **figée** : aucune fonction nouvelle en Rust.

**Elle n'est jamais livrée.** Le programme livré est la Station C (`c_port/`). La Station Rust
ne sert qu'aux preuves : les oracles `c_port/oracle-station*` s'appuient sur ses crates pour
écrire les corpus de parité, et les bancs comparent, sur 127.0.0.1, la Station C à la Station
Rust construite ici (`make test` dans `c_port/`, qui la trouve par `ST16RUST := ../oracle`).

À savoir :

- **Pages web et charte partagées.** L'interface web de la Station C est engendrée depuis les
  pages de la Station Rust (`crates/station-core/src/ui/`) et sa charte (`crates/charte/`) : elles
  restent ici, et la Station C les sert, intégrées à son programme.
- **`Cargo.lock`** est aussi la source de la page « À propos » de la Station C (liste des
  bibliothèques). Il est gardé tel quel, octet pour octet : le programme C reste identique à celui
  du dépôt du hub.
- **Contradiction connue, laissée telle quelle pour le moment** : l'installateur
  `deploy/station/install.sh` construit et installe encore la Station Rust (`cargo build -p
  rtkc-station`). Un installateur de la Station C fera l'objet d'une demande à part.
- Le dépôt du hub garde la même Station Rust à sa racine ; ce dossier en est la copie, faite par
  `scripts/separation-station/exporter.sh` (variante « oracle », par défaut). Seules les lignes de
  chemin des oracles qui la visent sont réécrites dans cette copie (`../../oracle/crates/…`).

Commandes (depuis ce dossier ; la version de Rust est fixée par `../rust-toolchain.toml`) :

```sh
cargo fetch --locked
cargo test --locked --workspace
cargo build --locked -p rtkc-station     # Station Rust des bancs et des essais de deploy/station
```

---

# `oracle/`: Rust reference Station — test reference, never shipped

This folder holds the **Rust reference Station**: its crates, its Cargo workspace and the IGN
RAF20 grid read by one of its tests. It is **frozen** and **never shipped**: the shipped program
is the C Station (`c_port/`). It only serves the parity proofs (oracles `c_port/oracle-station*`,
benches comparing the C Station to the Rust Station on 127.0.0.1). The web pages and the style
sheet of the C Station are generated from the pages kept here; `Cargo.lock` is also the source of
the C Station "About" page and is kept byte for byte. Known contradiction, left as is for
now: `deploy/station/install.sh` still builds and installs the Rust Station.

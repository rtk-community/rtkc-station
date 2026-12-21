<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Reproduire l'environnement d'essai et le parcours minimal (lot ST1)

Procédure rejouable, sans matériel et sans service extérieur : tout tourne sur 127.0.0.1, dans un
espace réseau sans sortie (`unshare -rn`). Elle a été suivie telle quelle pour ce lot.

## 1. Machine

Ubuntu 24.04 (x86_64), 4 processeurs, 16 Gio de mémoire suffisent ; prévoir environ 4 Go de
disque pour la construction et les preuves (dont ≈ 2 Go pour les oracles Rust). Les espaces de
noms utilisateur doivent être permis (`unshare -r -n true` doit réussir ; sur Ubuntu :
`sudo sysctl -w kernel.apparmor_restrict_unprivileged_userns=0`, comme dans la CI).

Paquets (dépôts Ubuntu seulement) :

```sh
sudo apt-get install -y gcc-14 clang-18 valgrind python3-cryptography \
  libevent-dev libjansson-dev libssl-dev zlib1g-dev libfaketime
```

Rust n'est utile qu'aux preuves de parité (Station Rust de référence, jamais livrée) :
`rustup` installe seul la version fixée par `rust-toolchain.toml` (1.100.1).

## 2. Versions exactes de ce lot

| Élément | Version |
| --- | --- |
| Révision | `main` `6d357eec0853bfa2176f1065b59f427323d912d6` + outils d'essai de la branche `claude/st0-st1` (aucun changement du code de la Station) |
| Système | Ubuntu 24.04.5 LTS, noyau 6.18 (conteneur), x86_64, 4 vCPU Xeon 2,1 GHz, 16 Gio |
| Compilateurs | gcc-14 14.2.0 (Ubuntu 14.2.0-4ubuntu2~24.04.2), clang 18.1.3 (1ubuntu1) |
| Bibliothèques | libevent 2.1.12-stable-9ubuntu2.3, OpenSSL 3.0.13, jansson 2.14-2build2, zlib 1.3.dfsg-3.1ubuntu2.3 |
| Outils | valgrind 3.22.0, Python 3.13.18, libfaketime 0.9.10, Rust 1.100.1 (dans le dépôt) |
| Programme essayé | `c_port/build/rtkc-station`, SHA-256 `7c8573ff1ba3c5e78dd78770fe9bbeafde685ffed8e79faa0f7d69b55552d282` (construit par `make -C c_port all`, gcc-14 `-O2`, liaison dynamique) ; annonce la version `0.1.0` |

## 3. Construire

```sh
git clone https://github.com/rtk-community/rtkc-station && cd rtkc-station
make -C c_port -j4 all                 # toute la Station C, ≈ 30 s
make -C c_port build/faux_recepteur    # faux récepteur du dépôt (flux simulé)
```

## 4. Parcours minimal récepteur → Station → caster → client

```sh
make -C c_port essai-parcours-minimal                         # profil S1, 60 s
make -C c_port essai-parcours-minimal PARCOURS_SCENARIO=lent PARCOURS_DUREE=300
```

Options : `PARCOURS_DUREE` (s), `PARCOURS_RESULTAT` (fichier JSON du résultat, défaut
`c_port/build/parcours-<scénario>.json`), `PARCOURS_ARGS` (par exemple `--chauffe 30
--port-base 25700 --dossier /tmp/parcours`, ou `--valgrind` pour lancer la Station sous
valgrind). Le script est `c_port/station-paquet/banc/parcours_minimal.py` ; son en-tête décrit le
montage. Il rend 0 si tout est bon, 1 sinon, et écrit un résumé lisible puis `RÉSULTAT : tout est
bon` ou `ÉCHEC`.

Entrées figées : faux récepteur `faux_recepteur rtcm` à graine fixe (41). Pour rejouer
exactement le même flux, une première passe peut l'enregistrer (`--ecrire-capture f.bin`) et les
suivantes le rejouer (`--capture f.bin`) ; la capture n'est pas versionnée (données simulées,
régénérables).

Ce que le parcours vérifie : chaque trame d'observation (MSM) écrite par le récepteur après la
chauffe arrive à chaque destination NTRIP (NTRIP 1 et 2), chez le rover et chez le client du
serveur TCP local, dans l'ordre, octet pour octet, CRC juste ; la 1005 issue de la position
déclarée est reçue ; l'état de chaque entrée et sortie est relevé dans `/api/status` ; la
position déclarée est lue dans `/api/position` sans session puis avec une session (mot de passe
factice créé au lancement).

## 5. Contrôles du dépôt

Commandes du dépôt (`INSTALL.md`, `.github/workflows/station.yml`) :

```sh
cargo fetch --locked --manifest-path oracle/Cargo.toml
for o in c_port/oracle-station*/; do cargo fetch --locked --manifest-path "$o/Cargo.toml"; done
make -C c_port ST16CARGO=/chemin/cible-cargo test       # oracles → corpus → comparaison, puis bancs
make -C c_port normes asan valgrind fuzz
(cd oracle && cargo fmt --all --check && cargo clippy --locked --workspace --all-targets -- -D warnings \
  && cargo test --locked --workspace)
```

Résultats de ce lot : § 6. Dernière CI de `main` (même révision) : réussie,
<https://github.com/rtk-community/rtkc-station/actions/runs/50821758419>.

## 6. Résultats des contrôles dans ce conteneur

<!-- complété après exécution -->

## 7. Nettoyage

```sh
make -C c_port clean          # build/ et build-station17/
rm -rf /chemin/cible-cargo    # oracles Rust
```

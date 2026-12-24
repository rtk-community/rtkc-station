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

Position de la base (1005 ou 1006), pourquoi elle part ou non sur chaque sortie :

```sh
make -C c_port essai-position-base      # 2 min 20, cinq Stations, faux récepteurs et faux casters
```

La durée tient aux délais de la Station (30 s, 60 s et 2 minutes). La CI joue cet essai avec
`test-station-chaines`. Le script est `c_port/station-chaines/banc/position_base.py` ; sa table
`CAS` donne le verdict permis à chaque instant.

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

Machine partagée avec d'autres travaux pendant ces contrôles (charge 7 à 12) : les durées ne sont
pas comparables à celles de la CI ; les résultats, eux, ne dépendent pas de la charge.

| Contrôle | Commande | Résultat |
| --- | --- | --- |
| Construction | `make -C c_port -j4 all` | **réussie**, sans avertissement, 30 s |
| Parité et bancs | `make -C c_port test` | **réussi** (code 0, 62 min) : 9 modules « IDENTIQUE » contre la Station Rust de référence — socle 746 437 cas, réseau 184 300, RINEX 1 076, chaînes 22 000, diagnostic 30 737, mise en route 30 400, appairage 48 000, ligne de commande 49 000, mises à jour 82 556 ; 0 écart. Bancs de bout en bout sur 127.0.0.1 : API 923, alertes 216, hub 262, chaînes 115, point 6 505, mise en route 345, routes d'écriture 357, exécutable 1 871, firmware 280 + 176, baux 48, mises à jour 89, mise à jour manuelle 139, récepteur 226, maintenance 55 comparaisons, 0 écart ; antennes 99 + 144 vérifications, 0 échec. Le premier lancement a été interrompu exprès pour libérer la machine pendant les mesures, puis relancé en entier |
| Module OSNMA (hors `make test`, voir constat N9) | `make -f Makefile -f station-osnma/osnma.mk BUILD=build-station17/osnma station-osnma`, puis ses deux essais et `station-osnma/banc/osnma.py` | **réussi** : 81 et 1 872 vérifications, banc 100 vérifications, 0 écart |
| Installation et mises à jour (`deploy/station`) | les 11 essais de la tâche `deploy` de la CI, contre la Station C | **11 / 11 réussis** ; moitié « Station Rust de référence » non relancée (CI de `main` au vert) |
| Parcours minimal | `make -C c_port essai-parcours-minimal` (S1 et lent) | **réussi** ; chiffres dans `mesures-initiales.md` |
| Parcours minimal sous valgrind | `PARCOURS_ARGS=--valgrind` | 0 erreur, aucune fuite ; 2 trames retardées au-delà de la fin de l'essai (constat N7) |
| Formatage de la référence Rust | `cargo fmt --all --check` (dans `oracle/`) | **réussi** |
| Normes (gcc-14 et clang-18, `-std=c23 -Werror`, corpus) | `make -C c_port normes` | **réussi** (code 0, 103 min sur machine chargée) : 10 groupes de modules compilés avec gcc-14 puis clang-18 en `-std=c23 -Wall -Wextra -Wpedantic -Werror`, sans avertissement C ; corpus rejoués avec chaque compilateur : 18 « IDENTIQUE », 0 écart (les seuls avertissements du journal viennent de la compilation des oracles Rust) |
| ASan + UBSan, valgrind, fuzz, clippy et essais Rust, licences, secrets | — | **non relancés ici** (durée, machine partagée) ; tous au vert sur la CI de `main` à la même révision : <https://github.com/rtk-community/rtkc-station/actions/runs/50821758419> |
| Contrôles de publication | `python3 -I tools/controle_publication.py` (avec `--essai`) | **réussis** sur la branche (noms, salle blanche, 61 pages sans lien mort, notes internes) |
| Pages Vigie dans un navigateur | contrôle ponctuel (Chrome `/usr/bin/google-chrome` piloté par Playwright) des pages Accueil, État › Liaisons et Flux | constats A7 et A8 vus à l'écran ; essais Vigie du dépôt (`make essai-vigie-station`…) **non relancés** (durée) |

## 7. Nettoyage

```sh
make -C c_port clean          # build/ et build-station17/
rm -rf /chemin/cible-cargo    # oracles Rust
```

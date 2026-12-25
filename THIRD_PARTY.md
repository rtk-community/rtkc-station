<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Composants d'autres projets

Inventaire de ce que la Station compile ou embarque et qui ne vient pas de ce projet (règle
du `REGLES.md` de la racine, § 5). Le reste du dépôt est écrit pour ce projet, sous AGPL-3.0-or-later
(fichier [`LICENSE`](LICENSE)). Établi le 10/12/2026 d'après les fichiers du
dépôt ; **rien n'est inventé** : une version ou un commit qui n'est écrit nulle part dans le
dépôt est dit « inconnu ».

## 1. Bibliothèques liées dans le programme livré (paquet de la Station C)

Le paquet (`c_port/station-paquet/construire.sh`) lie ces bibliothèques **en statique** : elles
sont donc **dans** les programmes `rtkc-station` et `rtkc-station-master` livrés. Elles
viennent des paquets `musl-dev gcc libevent-dev libevent-static openssl-dev openssl-libs-static
jansson-dev jansson-static zlib-dev zlib-static linux-headers` d'**Alpine 3.22** (dépôt `main`),
posés par `apk` dans une image `alpine:3.22` épinglée par son empreinte
(`sha256:49340b34…e898f`).

| Composant | Origine | Version | Licence | Avis |
|---|---|---|---|---|
| musl (bibliothèque C) | https://musl.libc.org, paquet Alpine `musl-dev` | **inconnue dans le dépôt** : celle d'Alpine 3.22 le jour de la construction, inscrite dans le fichier `CONSTRUCTION` du paquet | MIT | à joindre au paquet (texte de licence) |
| libevent | https://libevent.org, paquets Alpine `libevent-dev`, `libevent-static` | 2.1 (série exigée par `c_port/REGLES.md`) ; version exacte **inconnue dans le dépôt**, inscrite dans `CONSTRUCTION` | BSD-3-Clause | à joindre au paquet |
| OpenSSL | https://openssl.org, paquets Alpine `openssl-dev`, `openssl-libs-static` | 3.x ; version exacte **inconnue dans le dépôt**, inscrite dans `CONSTRUCTION` | Apache-2.0 | à joindre au paquet (texte de licence) |
| jansson | https://github.com/akheron/jansson, paquets Alpine `jansson-dev`, `jansson-static` | **inconnue dans le dépôt**, inscrite dans `CONSTRUCTION` | MIT | à joindre au paquet |
| zlib | https://zlib.net, paquets Alpine `zlib-dev`, `zlib-static` | **inconnue dans le dépôt**, inscrite dans `CONSTRUCTION` | Zlib | mention d'origine conseillée |
| bibliothèque d'exécution de GCC (`libgcc`) | paquet Alpine `gcc` | **inconnue dans le dépôt** | GPL-3.0-or-later avec l'exception GCC Runtime Library 3.1 | **non vérifié** qu'elle soit liée : `clang-18` la prend dans la racine Alpine s'il en a besoin ; à relever sur un paquet construit |
| en-têtes du noyau Linux | paquet Alpine `linux-headers` | **inconnue dans le dépôt** | GPL-2.0-only WITH Linux-syscall-note | en-têtes seulement, à la compilation : rien de lié |

Avis : aujourd'hui le paquet ne contient que [`LICENSE`](LICENSE) (AGPL). Les licences MIT, BSD
et Apache-2.0 ci-dessus demandent que leur texte accompagne un programme distribué : **à
ajouter au paquet avant toute diffusion** (par `c_port/station-paquet/construire.sh`). Les versions exactes ne sont pas fixées dans ce dépôt : chaque paquet construit les
inscrit dans son fichier `CONSTRUCTION` (sortie de `apk info -v`).

Pour construire et essayer sur un PC (Ubuntu 24.04), les mêmes bibliothèques viennent des paquets
`-dev` du système, liées dynamiquement : rien n'est embarqué.

### Image de conteneur

La recette [station.Dockerfile](deploy/docker/station.Dockerfile) utilise l’image officielle
`debian:trixie-slim@sha256:faa19aad47c2bab02ff384beff2e98af8a452d6a089015a639b502e123d48979`
pour la construction et l’exécution. Le programme C23 y est lié **dynamiquement** à la glibc
(`libc`, `libm`), à libevent 2.1 (`core`, `extra`, `openssl`), à OpenSSL 3 (`libssl`, `libcrypto`)
et à zlib. Le chargement inclut aussi `libzstd` par dépendance indirecte. Les versions des
paquets Debian installés par `apt` ne sont pas figées. Les notices de licence des paquets
se trouvent sous `/usr/share/doc/<paquet>/copyright` dans l’image.

## 2. Code et données repris ou réécrits d'après d'autres projets

| Fichier(s) | Origine (projet, adresse) | Version ou commit | Licence | À remplacer par |
|---|---|---|---|---|
| Fichier des antennes de l'IGS `igs20.atx` : **ni dans le dépôt, ni dans l'export, ni dans le programme** (l'ancien extrait `antennes-igs.js` est retiré). La Station C le télécharge chez l'utilisateur, seulement s'il l'allume (éteint par défaut), depuis l'adresse réglée ; lu par `c_port/station-antennes/` (code du projet) | IGS, https://files.igs.org/pub/station/general/igs20.atx (adresse par défaut, réglable) : noms des antennes de récepteur et décalage G01 du centre de phase | la dernière publiée au moment du téléchargement (édition, par exemple `igs20_2447`, et SHA-256 affichées dans les réglages de la Station) | données publiques de l'IGS, **non redistribuées**. Réponse de l'IGS du 11/12/2026, par son comité des produits d'antennes : `igs20.atx` est utilisable, dans sa version actuelle ou une version antérieure, avec le logiciel libre ; l'IGS souhaite que chacun ait la dernière version et suggère de la télécharger sur son site. L'IGS est citée comme source dans la page de réglages. Citation recommandée par l'IGS : Johnston, G., Riddell, A., Hausler, G. (2017), « The International GNSS Service », *Springer Handbook of Global Navigation Satellite Systems*, pp. 967–982, Springer, https://doi.org/10.1007/978-3-319-42928-1_33. Voir `docs/publication/reponse-igs.md` | rien : rien n'est copié |
| `oracle/crates/station-core/src/firmware_unicore.rs` et son port C `c_port/station-majour/src/st_firmware_unicore.c` : protocole du chargeur série des récepteurs Unicore UM980/UM982 (séquence d'entrée, XMODEM-1K et sa somme de contrôle), **réécrit** d'après Decipede (ce que dit la documentation du fichier Rust) | Decipede, https://github.com/philippebourcier/decipede (`src/um980_fw.c`) | commit **inconnu** (non noté à l'écriture) | BSD-3-Clause (« Copyright (c) 2026, the decipede authors ») | protocole décrit par Unicore, ou relevé sur un UM980 de banc |
| `oracle/espace-rover/releve/data/raf20.bin` (avec sa notice `LISEZMOI.md`) : grille RAF20 de l'IGN, **lue seulement par un essai** de la référence Rust (`raf20_ecart_crete`, `oracle/crates/gnss-engine`) ; pas dans les programmes | IGN, https://geodesie.ign.fr/index.php?page=grilles, par PROJ-data (`fr_ign/fr_ign_RAF20.tif`, SHA-256 `dc0cc2a3…25605`) | version 2021, téléchargée le 05/11/2026 | Licence Ouverte Etalab 2.0 (source citée dans `LISEZMOI.md`) | rien : donnée de référence |

Avis sur Decipede : la BSD-3 demande de garder sa mention de droits et son texte. Ils sont
reproduits en entier en tête de `firmware_unicore.rs`. Le fichier C, port du fichier Rust, n'a pas
encore cette mention d'origine : à ajouter de la même façon.

Avis sur le socle GNSS en C (`c_port/src`, `c_port/engine/src`) : certains fichiers
reproduisent, pour la parité au bit près avec la référence Rust, le comportement de la crate
`rtcm-rs` 0.11 (MIT OR Apache-2.0 ; numéros de signaux MSM, arrondis des champs). Le dépôt du hub
n'inscrit comme emprunt que la table `gc_rtcm_tables.h`, **qui ne part pas** dans ce dépôt (elle
sert au hub seul). À confirmer à l'audit que le reste est bien un comportement reproduit et non du
code repris.

## 3. Paquets Rust de la référence et des oracles

La **Station Rust de référence** (`oracle/`, figée, référence de test, jamais livrée) et les **oracles** des preuves
(`c_port/oracle-station*`) compilent des paquets de crates.io. Leur liste complète, avec version,
licence et empreinte, est [`docs/tiers-rust.md`](docs/tiers-rust.md), produite à l'export depuis
les `Cargo.lock`. Aucun n'est dans le programme livré (la Station C). Leurs licences sont
contrôlées par la CI (cargo-deny, [`deny.toml`](deny.toml)).

## 4. Outils de construction (pas dans les programmes)

`clang-18`, `ld.lld`, `llvm-strip-18` (LLVM, Apache-2.0 WITH LLVM-exception), `gcc-14` (GPL-3.0),
Docker et l'image `alpine:3.22` pour la racine de construction, Rust 1.100.1 (`rust-toolchain.toml`),
et dans la CI : gitleaks 8.30.1 (MIT) et cargo-deny 0.22.3 (MIT OR Apache-2.0). Ils servent à
construire ou à vérifier ; rien d'eux n'est copié dans les programmes, hors la bibliothèque
d'exécution de GCC si elle est liée (§ 1).

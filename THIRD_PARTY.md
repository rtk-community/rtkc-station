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
zlib-dev zlib-static jansson-dev jansson-static linux-headers` d'**Alpine 3.22** (dépôt `main`),
posés par `apk` dans une image `alpine:3.22` épinglée par son empreinte
(`sha256:49340b34…e898f`).

| Composant | Origine | Version | Licence | Texte dans le paquet |
|---|---|---|---|---|
| musl (bibliothèque C) | https://musl.libc.org, paquet Alpine `musl-dev` | 1.2.5 | MIT ; BSD-2-Clause pour la copie de mémoire sur ARM 32 bits (paquet armv7) | `licences/musl.txt`, `licences/musl-memcpy-arm.txt` (le premier cite cette seconde licence sans en donner le texte) |
| libevent | https://libevent.org, paquets Alpine `libevent-dev`, `libevent-static` | 2.1.13 | BSD-3-Clause | `licences/libevent.txt` |
| OpenSSL | https://openssl.org, paquets Alpine `openssl-dev`, `openssl-libs-static` | 3.5.10 | Apache-2.0 | `licences/openssl.txt` (OpenSSL 3.5.10 n'a pas de fichier `NOTICE`) |
| zlib | https://zlib.net, paquets Alpine `zlib-dev`, `zlib-static` | 1.4 | Zlib | `licences/zlib.txt` |
| Jansson (calcul de position, sources communes avec le hub) | https://github.com/akheron/jansson, paquets Alpine `jansson-dev`, `jansson-static` | 2.14.1 | MIT ; licence de Lucent Technologies pour la conversion des nombres (`src/dtoa.c`) | `licences/jansson.txt` (les deux textes) |
| bibliothèque d'exécution de GCC (`libgcc` et ses fichiers de démarrage) | paquet Alpine `gcc` | 14.2.0 | GPL-3.0-or-later avec l'exception GCC Runtime Library 3.1 | `licences/libgcc-GPL-3.0.txt`, `licences/libgcc-exception-3.1.txt` : `clang-18` la prend dans la racine Alpine pour tout programme statique |
| en-têtes du noyau Linux | paquet Alpine `linux-headers` | **inconnue dans le dépôt** | GPL-2.0-only WITH Linux-syscall-note | en-têtes seulement, à la compilation : rien de lié |

Avis : ces textes accompagnent chaque paquet, dans son dossier `licences/`. Ils sont gardés dans
[`c_port/station-paquet/licences/`](c_port/station-paquet/licences/versions.tsv), copiés octet pour
octet depuis les sources de chaque version ; `versions.tsv` donne la version, l'origine et
l'empreinte de chacun. Alpine peut changer de version d'un jour à l'autre : la construction
s'arrête si une version liée n'est plus celle du tableau, et la publication refuse un paquet où un
texte manque ou diffère (`tools/licences_paquet.py`). Les versions exactes, révision Alpine
comprise, sont aussi dans le fichier `CONSTRUCTION` du paquet (sortie de `apk info -v`). Les
paquets 1.0.0-rc.1, faits avant ce contrôle, ne contiennent que [`LICENSE`](LICENSE) (AGPL).

Pour construire et essayer sur un PC (Ubuntu 24.04), les mêmes bibliothèques viennent des paquets
`-dev` du système, liées dynamiquement : rien n'est embarqué.

## 2. Code et données repris ou réécrits d'après d'autres projets

| Fichier(s) | Origine (projet, adresse) | Version ou commit | Licence | À remplacer par |
|---|---|---|---|---|
| Fichier des antennes de l'IGS `igs20.atx` : **ni dans le dépôt, ni dans l'export, ni dans le programme** (l'ancien extrait `antennes-igs.js` est retiré). La Station C le télécharge chez l'utilisateur, seulement s'il l'allume (éteint par défaut), depuis l'adresse réglée ; lu par `c_port/station-antennes/` (code du projet) | IGS, https://files.igs.org/pub/station/general/igs20.atx (adresse par défaut, réglable) : noms des antennes de récepteur et décalage G01 du centre de phase | la dernière publiée au moment du téléchargement (édition, par exemple `igs20_2447`, et SHA-256 affichées dans les réglages de la Station) | données publiques de l'IGS, **non redistribuées**. Réponse de l'IGS du 11/12/2026, par son comité des produits d'antennes : `igs20.atx` est utilisable, dans sa version actuelle ou une version antérieure, avec le logiciel libre ; l'IGS souhaite que chacun ait la dernière version et suggère de la télécharger sur son site. L'IGS est citée comme source dans la page de réglages. Citation recommandée par l'IGS : Johnston, G., Riddell, A., Hausler, G. (2017), « The International GNSS Service », *Springer Handbook of Global Navigation Satellite Systems*, pp. 967–982, Springer, https://doi.org/10.1007/978-3-319-42928-1_33. Voir `docs/publication/reponse-igs.md` | rien : rien n'est copié |
| `oracle/crates/station-core/src/firmware_unicore.rs` et son port C `c_port/station-majour/src/st_firmware_unicore.c` : protocole du chargeur série des récepteurs Unicore UM980/UM982 (séquence d'entrée, XMODEM-1K et sa somme de contrôle), **réécrit** d'après Decipede (ce que dit la documentation du fichier Rust) | Decipede, https://github.com/philippebourcier/decipede (`src/um980_fw.c`) | commit **inconnu** (non noté à l'écriture) | BSD-3-Clause (« Copyright (c) 2026, the decipede authors ») | protocole décrit par Unicore, ou relevé sur un UM980 de banc |
| `oracle/espace-rover/releve/data/raf20.bin` (avec sa notice `LISEZMOI.md`) : grille RAF20 de l'IGN, **lue seulement par un essai** de la référence Rust (`raf20_ecart_crete`, `oracle/crates/gnss-engine`) ; pas dans les programmes | IGN, https://geodesie.ign.fr/index.php?page=grilles, par PROJ-data (`fr_ign/fr_ign_RAF20.tif`, SHA-256 `dc0cc2a3…25605`) | version 2021, téléchargée le 05/11/2026 | Licence Ouverte Etalab 2.0 (source citée dans `LISEZMOI.md`) | rien : donnée de référence |

Avis sur Decipede : la BSD-3 demande de garder sa mention de droits et son texte, dans les sources
comme avec le programme. Ils sont reproduits en entier en tête de `firmware_unicore.rs` et de
`st_firmware_unicore.c`, et le paquet porte le fichier de licence du projet
(`licences/decipede.txt`, contrôlé comme ceux du § 1). Les paquets 1.0.0-rc.1 ne l'ont pas.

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
d'exécution de GCC (§ 1).

## 5. Images système (deploy/station/image)

Rien de ceci n'est dans le dépôt ni dans le paquet de la Station : ces composants sont pris à la
construction d'une image ([`docs/images.md`](docs/images.md)) et **se trouvent dans l'image**, avec
leurs licences dans `/usr/share/doc/`. Les versions exactes sont dans `/etc/rtkc-image`.

| Composant | Version | Licence | Ce qu'elle permet |
| --- | --- | --- | --- |
| Debian 13 (noyau, système) | celle du jour | celle de chaque paquet, DFSG ; plus `non-free-firmware` | redistribution ; sources sur debian.org |
| U-Boot (Orange Pi Zero 3) | v2026.10, commit `5508406582f6f7120dce0c4b3059819a41788db2` | GPL-2.0 | redistribution, en donnant accès aux sources de ce commit |
| Trusted Firmware-A (Orange Pi Zero 3) | lts-v2.14.9, commit `16868ce4eafdbf7903fcd7eb15429d4e8b258de4` | BSD-3-Clause | redistribution, mention gardée |
| Firmware de démarrage du Raspberry Pi (`raspi-firmware`) | celle du jour | `LICENCE.broadcom`, **sans sources** | redistribution sans modification, seulement pour un appareil Raspberry Pi, mention et avertissement gardés |
| Noyau du Raspberry Pi (`linux-image-rpi-*`) | celui du jour | GPL-2.0 | redistribution, en donnant accès aux sources |

La clé du dépôt de paquets de Raspberry Pi vient de `pi-gen` (commit
`ac7da68984dee90bee0e581a3dd2af067ec824bd`), empreinte SHA-256 vérifiée. **Publier une image**,
c'est redistribuer tout ceci : les sources GPL doivent rester accessibles aux mêmes versions.

## 6. Programme extérieur, jamais distribué (facultatif)

Rien de ce programme n'est dans le dépôt, les paquets ou les images. À la demande de la personne qui administre la Station,
`deploy/station/rtkc-pride` le prend chez son éditeur, le construit sur sa machine et l'installe dans
`/opt/pride-pppar`. La Station le lance comme un programme à part ([guide](docs/guides/second-calcul-pride.md)).

| Composant | Origine | Version | Licence | Remarques |
| --- | --- | --- | --- | --- |
| PRIDE PPP-AR (PrideLab, université de Wuhan) | https://github.com/PrideLab/pride-pppar | 3.3.0, commit `4eadc6900a7ae6f2cf2026879892399c939b0f64` | GPL-3.0 (`LICENSE.txt`, laissé dans le dossier) | quelques fichiers n'ont pas de licence écrite. Neuf fichiers de `src/otl/` interdisent la copie sans accord écrit : ce dossier n'est ni téléchargé ni construit |

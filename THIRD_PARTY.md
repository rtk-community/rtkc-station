<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Composants d'autres projets

Inventaire de ce que la Station compile ou embarque et qui ne vient pas de ce projet (règle
du `REGLES.md` de la racine, § 5). Le reste du dépôt est écrit pour ce projet, sous AGPL-3.0-or-later
(fichier [`LICENSE`](LICENSE)). Établi le 10/12/2026 d'après les fichiers du
dépôt, complété le 29/12/2026 ; **rien n'est inventé** : une version ou un commit qui n'est écrit
nulle part dans le dépôt est dit « inconnu ».

Les programmes extérieurs que la Station **appelle** (rclone, smartctl, commandes du système) ne sont
pas ici : ils ont leur fiche dans [`tiers/`](tiers/LISEZMOI.md).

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
| `oracle/crates/gnss-engine/src/lambda.rs` et son port C `c_port/engine/src/ge_lambda.c` : résolution des ambiguïtés entières (méthode LAMBDA). Fonctions `ltdl`, `gauss`, `perm`, `reduction` et `search` **adaptées** de `LD`, `gauss`, `perm`, `reduction` et `search`. Relues côte à côte le 29/12/2026 : mêmes étapes, même ordre, même seuil. Le reste du fichier (taux de réussite, fixation partielle, recherche interrompue) est à nous. **Dans le programme livré** | RTKLIB de T. Takasu, `src/lambda.c` ; comparé à RTKLIB-EX, https://github.com/rtklibexplorer/RTKLIB | version d'origine **inconnue** (non notée à l'écriture) ; comparé à v2.5.1, commit `62d4677ed8425a4e2748c6d390b500d1afb493fc` | BSD-2-Clause (« Copyright (c) 2007-2020, T. Takasu ») : [`rtklib.txt`](c_port/station-paquet/licences/rtklib.txt) | notre propre écriture, d'après de Jonge et Tiberius (1996) et Chang, Yang et Zhou (2005). Socle commun : se corrige dans le dépôt du hub |
| `c_port/engine/src/cp_linalg.c` et `c_port/include/c_port/linalg.h` : calcul matriciel (produit, Cholesky, LU, SVD), **porté** pas à pas du Rust vers le C pour des résultats identiques. **Dans le programme livré** | nalgebra, https://github.com/dimforge/nalgebra ; noyau du produit de matrices de matrixmultiply, https://github.com/bluss/matrixmultiply | nalgebra 0.33.3 ; matrixmultiply 0.3.11 | nalgebra : Apache-2.0, [`nalgebra.txt`](c_port/station-paquet/licences/nalgebra.txt) ; matrixmultiply : MIT OR Apache-2.0, pris sous MIT, [`matrixmultiply.txt`](c_port/station-paquet/licences/matrixmultiply.txt) | notre propre calcul matriciel, quand les résultats n'ont plus à suivre ceux du Rust au bit près. Socle commun : se corrige dans le dépôt du hub |
| `c_port/station-reseau/src/st_serde.c`, `c_port/station/src/st_json.c` et `st_pow10.h` : lecture du JSON, **portée** de `de.rs` et `read.rs` (nombres, chaînes, erreurs et leur position). **Dans le programme livré** | serde_json, https://github.com/serde-rs/json ; chemin des erreurs de serde_path_to_error, https://github.com/dtolnay/path-to-error | serde_json 1.0.154 ; serde_path_to_error : version non écrite dans le fichier | MIT OR Apache-2.0, pris sous MIT (texte sans nom de titulaire) : [`serde_json.txt`](c_port/station-paquet/licences/serde_json.txt) | notre propre lecteur JSON, quand les réponses n'ont plus à suivre celles du Rust octet pour octet |
| `c_port/station/src/st_toml.c`, `st_tedit.c` et `c_port/station-cli/src/st_cfgtoml.c` : lecture et écriture de `station.toml` sans perdre les commentaires, **portées**. **Dans le programme livré** | toml-rs, https://github.com/toml-rs/toml : `toml_parser`, `toml`, `toml_datetime`, `toml_edit`, `toml_writer` | 1.1.5, 1.2.1, 1.1.3, 0.25.19, 1.2.0 | MIT OR Apache-2.0, pris sous MIT (« Copyright (c) Individual contributors ») : [`toml.txt`](c_port/station-paquet/licences/toml.txt) | notre propre lecteur TOML |
| `c_port/station/src/st_url.c` : analyse des adresses et des noms de domaine avec accents, **portée** de `parser.rs`, `host.rs`, `uts46.rs` et `punycode.rs`. **Dans le programme livré** | rust-url, https://github.com/servo/rust-url : `url`, `idna` | 2.5.8 ; 1.1.0 | MIT OR Apache-2.0, pris sous MIT (« Copyright (c) 2013-2025 The rust-url developers ») : [`url.txt`](c_port/station-paquet/licences/url.txt) | notre propre lecteur, d'après la norme WHATWG et l'UTS 46 |
| `c_port/station/src/st_keyrot.c` (`st_chrono_parse_utc`), `st_correction.c` (`st_parse_rfc3339`) et `c_port/station-diag/src/st_diag_kernel.c` : lecture des dates, mêmes règles et mêmes textes d'erreur que chrono. **Dans le programme livré** | chrono, https://github.com/chronotope/chrono | 0.4.45 | MIT OR Apache-2.0, pris sous MIT (« Copyright (c) 2014, Kang Seonghoon. ») : [`chrono.txt`](c_port/station-paquet/licences/chrono.txt) | notre propre lecteur de dates RFC 3339 |
| `c_port/leve/chrono.c` (copie octet pour octet du hub) : dates, reprises de `format/` de chrono. **Dans le programme livré** | chrono, https://github.com/chronotope/chrono | 0.4.45 | MIT OR Apache-2.0, pris sous MIT (« Copyright (c) 2014--2026, Kang Seonghoon and contributors ») : [`chrono.txt`](c_port/station-paquet/licences/chrono.txt) | notre propre lecteur de dates. Fichier commun : se corrige dans le dépôt du hub |
| `c_port/station-reseau/src/st_mail.c` : courriel des alertes. Pliage des en-têtes (`ew_*`) **porté** d'email-encoding ; lecture des adresses et des réponses SMTP d'après lettre et email_address ; quoted-printable (`qp_*`) d'après quoted_printable. **Dans le programme livré** | https://github.com/lettre/lettre, https://github.com/lettre/email-encoding, https://crates.io/crates/email_address, https://crates.io/crates/quoted_printable | lettre 0.11.24 et 0.11.26 ; email-encoding 0.4.3 et 0.4.4 ; email_address 0.2.9 ; quoted_printable 0.5.2 | MIT ([`lettre.txt`](c_port/station-paquet/licences/lettre.txt), [`email_address.txt`](c_port/station-paquet/licences/email_address.txt)) ; MIT OR Apache-2.0, pris sous MIT ([`email-encoding.txt`](c_port/station-paquet/licences/email-encoding.txt)) ; 0BSD (quoted_printable, aucun avis exigé) | notre propre écriture, d'après les RFC 2045, 2047, 5321 et 5322 |
| `c_port/station/src/st_idna_tables.h`, `st_unicode_tables.h` et `c_port/station-diag/src/st_casse_tables.h` : **tables de données** Unicode, produites par nos oracles. **Dans le programme livré** | Unicode, https://www.unicode.org, par ICU4X (`idna_adapter`) et par la bibliothèque standard de Rust | idna_adapter 1.2.2 et ICU4X 2.4.0 ; Rust : version de l'oracle | Unicode-3.0 : [`unicode.txt`](c_port/station-paquet/licences/unicode.txt) | tables tirées directement des fichiers d'Unicode |
| `c_port/vigie/polices/` (cinq polices, empreintes dans son `README.md`) et `oracle/crates/charte/polices/` (la première seulement) : fichiers d'origine, **non modifiés**. **Dans le programme livré**, qui les envoie au navigateur | Bricolage Grotesque, https://github.com/ateliertriay/bricolage ; IBM Plex Sans et IBM Plex Mono (IBM) ; copiés de Google Fonts, https://github.com/google/fonts | branche `main` du 06/12/2026 | SIL Open Font License 1.1, textes à côté des polices et envoyés avec elles (`OFL-BricolageGrotesque.txt`, `OFL-IBMPlex.txt`), relus identiques à l'origine le 29/12/2026. Nom réservé « Plex » : une version modifiée devrait changer de nom | rien : polices de caractères, pas du code |
| `c_port/engine/src/cp_rng.c` et `c_port/include/c_port/rng.h` : générateur aléatoire reproductible des simulations, **porté** ; `c_port/engine/src/cp_zig_tables.h` : tables de `rand_distr` (`ziggurat_tables.rs`) recopiées. Compilé dans la bibliothèque du moteur ; **absent du programme livré** (aucun symbole, contrôlé le 29/12/2026) | projet Rand, https://github.com/rust-random/rand : `rand`, `rand_chacha`, `rand_core`, `rand_distr` | séries 0.8, 0.3, 0.6 ; rand_distr 0.4.3 | MIT OR Apache-2.0, pris sous MIT ; avis plus bas | notre propre générateur. Socle commun : se corrige dans le dépôt du hub |
| `c_port/station-majour/tests/g_mz_deflate.c` et `.h` : compresseur deflate, traduit ligne à ligne. **Essais seulement**, jamais dans le programme livré. Mentions de droits et texte MIT en tête du fichier | miniz_oxide, https://github.com/Frommi/miniz_oxide ; conduite d'appel de flate2, https://github.com/rust-lang/flate2-rs | 0.9.1 ; 1.1.11 | MIT OR Zlib OR Apache-2.0 ; MIT OR Apache-2.0 ; pris sous MIT | rien d'embarqué : à retirer quand les entrées de cet essai n'ont plus à suivre celles du Rust |
| `oracle/espace-rover/releve/data/raf20.bin` (avec sa notice `LISEZMOI.md`) : grille RAF20 de l'IGN, **lue seulement par un essai** de la référence Rust (`raf20_ecart_crete`, `oracle/crates/gnss-engine`) ; pas dans les programmes | IGN, https://geodesie.ign.fr/index.php?page=grilles, par PROJ-data (`fr_ign/fr_ign_RAF20.tif`, SHA-256 `dc0cc2a3…25605`) | version 2021, téléchargée le 05/11/2026 | Licence Ouverte Etalab 2.0 (source citée dans `LISEZMOI.md`) | rien : donnée de référence |

Avis sur Decipede : la BSD-3 demande de garder sa mention de droits et son texte, dans les sources
comme avec le programme. Ils sont reproduits en entier en tête de `firmware_unicore.rs` et de
`st_firmware_unicore.c`, et le paquet porte le fichier de licence du projet
(`licences/decipede.txt`, contrôlé comme ceux du § 1). Les paquets 1.0.0-rc.1 ne l'ont pas.

Les licences de ce tableau ajoutées le 29/12/2026 ont été lues dans le fichier de licence de la version
citée. Leurs textes sont gardés dans `c_port/station-paquet/licences/` et partent dans chaque paquet
construit depuis ; les paquets publiés avant ne les ont pas. Le code venu de Rust a été rapproché de sa
source par sondage, pas ligne à ligne.

Avis sur Rand : « Copyright 2018 Developers of the Rand project » pour les quatre, et « Copyright (c) 2014
The Rust Project Developers » pour `rand`, `rand_chacha` et `rand_core`. Le texte MIT est celui de
[`serde_json.txt`](c_port/station-paquet/licences/serde_json.txt).

**Comportement reproduit, sans emprunt inscrit** : ces fichiers disent imiter un autre projet, et aucun
code repris n'y a été trouvé au sondage. À confirmer à l'audit.

- `ge_ubx.c`, `ge_sbf.c` et les conventions de signe de `ge_models.c` : disposition des données et
  signes comme RTKLIB ;
- `ge_tides.c` : même découpage que la routine DEHANTTIDEINEL de l'IERS, réécrit d'après ses Conventions
  2010 ; un essai emploie son cas publié. Licence de cette routine : non vérifiée ;
- `ge_crinex.c` : format de Hatanaka, écrit d'après sa publication et comparé à RNX2CRX ;
- `st_mu_tar.c` et `st_records.c` : mêmes refus que flate2, miniz_oxide et tar ; la décompression est
  faite par zlib ;
- `st_netc.c` : mêmes échanges que reqwest, hyper et lettre ; `st_age.c` : format public age ;
- `st_rtkbase.c` : lit les réglages de RTKBase, rien de son code.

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
et dans la CI : gitleaks 8.30.1 (MIT), cargo-deny 0.22.3 (MIT OR Apache-2.0) et playwright-core 1.63.0
(Apache-2.0), qui pilote le navigateur des essais de pages. Ils servent à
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

## 6. Programme « Trouver ma Station » (`c_port/trouver-station`)

Programme à part, pour ordinateur, construit par Zig 0.14.1 (MIT, paquet PyPI `ziglang` aux empreintes
fixées dans [`livraison/zig.txt`](c_port/trouver-station/livraison/zig.txt)). Zig lie ces morceaux dans
les fichiers livrés. Leurs textes sont dans chaque programme, au lien « Licences et code source » de sa page.

| Composant | Où | Version | Licence | Texte |
|---|---|---|---|---|
| compiler-rt de Zig et code de démarrage | les six programmes | 0.14.1 | MIT | [`zig.txt`](c_port/trouver-station/licences/zig.txt) |
| musl | Linux | 1.2.5 | MIT | [`musl.txt`](c_port/station-paquet/licences/musl.txt) |
| mingw-w64 (démarrage et bibliothèque C) | Windows | 13.0, copie fournie par Zig | ZPL-2.1, et parties BSD ou du domaine public | [`mingw-w64.txt`](c_port/trouver-station/licences/mingw-w64.txt) |

Windows et macOS fournissent eux-mêmes leurs bibliothèques système : elles ne sont pas livrées.

## 7. Programme extérieur, jamais distribué (facultatif)

Rien de ce programme n'est dans le dépôt, les paquets ou les images. À la demande de la personne qui administre la Station,
`deploy/station/rtkc-pride` le prend chez son éditeur, le construit sur sa machine et l'installe dans
`/opt/pride-pppar`. La Station le lance comme un programme à part ([guide](docs/guides/second-calcul-pride.md)).

| Composant | Origine | Version | Licence | Remarques |
| --- | --- | --- | --- | --- |
| PRIDE PPP-AR (PrideLab, université de Wuhan) | https://github.com/PrideLab/pride-pppar | 3.3.0, commit `4eadc6900a7ae6f2cf2026879892399c939b0f64` | GPL-3.0 (`LICENSE.txt`, laissé dans le dossier) | quelques fichiers n'ont pas de licence écrite. Neuf fichiers de `src/otl/` interdisent la copie sans accord écrit : ce dossier n'est ni téléchargé ni construit |

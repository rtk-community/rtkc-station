# Oracles de parité de la Station figés (sortie du Rust, étapes 5 à 8)

Les oracles Rust de la Station (`c_port/oracle-station*`) écrivent des corpus de 35 Mo à 1,2 Go :
trop pour le dépôt. Comme pour le moteur et gnss-vrs (lot 3 bis), on garde ici seulement :

- `<oracle>.sommes.tsv` : pour chaque fonction, le nombre de cas et les SHA-256 de la colonne des
  entrées et de celle des sorties du Rust (ligne `*` : le corpus entier) ;
- `<oracle>.blocs.tsv` : les mêmes sommes par blocs de 256 cas, pour dire où se trouve un écart ;
- `station-rinex.instants` : les instants (heure, numéro de processus) que l'oracle rinex a lus
  pendant le gel, pour que le générateur C refasse les mêmes entrées ;
- `<oracle>.lus` (socle et mises à jour) : SHA-256 des fichiers que le générateur C lit, dans le
  dépôt, pour refaire les entrées (voir « Fichiers lus par les générateurs ») ;
- `LISEZ-MOI.md` : commit des sources, version de Rust, tableau des corpus et SHA-256 de chaque
  fichier figé (vérifiés avant chaque rejeu).

Un générateur C des entrées par oracle (`station-miseenroute/tests/g_miseenroute.c`,
`station-appairage/tests/g_appairage.c`, `station-rinex/tests/g_rinex.c` à l'étape 5 ;
`station-cli/tests/g_cli.c`, `station-chaines/tests/g_chaines.c` à l'étape 6 ;
`station-diag/tests/g_diag.c`, `station-reseau/tests/g_reseau.c` à l'étape 7 ;
`station/tests/g_station*.c` (socle) et `station-majour/tests/g_majour*.c` (mises à jour) à
l'étape 8 ; outils communs
`include/st_test/sgel.h` et `sgel_json.h`) refait la colonne des entrées de l'oracle au bit près,
avec le même tirage (splitmix64) que l'oracle Rust.

## Écrire le gel (avec le Rust)

    make geler-oracles-station

Deux passages de chaque oracle Rust, comparés : les sorties doivent être identiques ; les entrées
aussi, sauf `srx_sigqual` (numéro de processus), `srx_run` et `srx_run_long` (heure de départ), que
le générateur C doit alors refaire pour **les deux** passages à partir de leurs instants. Le second
passage de mise en route et d'appairage tourne 25 h plus tard (libfaketime). L'oracle rinex tourne
en deux morceaux : boucles et `run` avec un départ fixe qui avance, `declare` sous une heure figée.
Rien n'est écrit au moindre écart. Le gel entre dans le dépôt par un commit « gel : » seul.

    make geler-oracles-station GO_REFAIRE="station-cli station-chaines"

ne refait que les oracles nommés ; les sommes des autres sont gardées telles quelles, après
vérification de leurs SHA-256 contre l'ancien `LISEZ-MOI.md` (le nouveau dit lesquels sont refaits
et lesquels sont gardés). Un oracle peut déclarer, avec sa raison, des fonctions mises à part
(`SPECIAUX` de `station/geler_oracles.py`, écrites dans le `LISEZ-MOI.md`) : exclues, ou jugées sur
leurs sorties seules (`tools/gel_sommes.py --sorties-seules`) quand leurs entrées sont tirées au
hasard par l'oracle (clés de chiffrement). Déclarées à ce jour : `sd_bk_archive` (diagnostic,
exclue, vérifiée par l'aller-retour C de `station-diag/tests/c_bk_archive.c`), `sd_bk_run`
(diagnostic, sorties seules) et `st_garde_oubli` (socle, sorties seules : son entrée porte un jeton
tiré au hasard par l'oracle Rust à chaque passage). Toutes les fonctions des mises à jour sont
figées en entier.

Écart voulu du C dans la purge des sauvegardes (`include/station/st_backup.h`) : l'essai
`h_backup.c` rend pour `sd_bk_ours` la règle du Rust et contrôle à part celle du C (nom exact), et
pour `sd_bk_run` il vérifie l'identifiant et l'avis de purge impossible, puis les retire (comme le
journal que l'essai pose d'avance). Dans `sd_backup_archive`, il vérifie que les dossiers cachés ou trop
profonds de `secrets/` et `receiver/` sont signalés, eux seuls, puis retire ces lignes. Les sommes figées ne changent pas.

## Rejouer sans le Rust

    make gel-oracles-station

(appelé aussi par `station-c-un`, donc par `test-`, `normes-`, `asan-` et `valgrind-station-c`).
Vérifie les SHA-256 du `LISEZ-MOI.md`, puis pour chaque oracle : le générateur C écrit les entrées,
le programme d'essai C calcule ses sorties (`GC_HARNESS_SORTIES`), et `tools/gel_sommes.py
--verifier` compare entrées et sorties aux sommes du Rust (« GEL : IDENTIQUE » attendu).

## Figés

| Oracle | Cas | Étape |
| --- | ---: | --- |
| `station-miseenroute` | 30 400 | 5 |
| `station-appairage` | 48 000 | 5 |
| `station-rinex` | 1 076 | 5 |
| `station-cli` (exécutable : configuration, assistant, récepteurs) | 49 000 | 6 |
| `station-chaines` (moteur des chaînes : caster local, chaînes, récepteurs, branchements) | 22 000 | 6 |
| `station-diag` (diagnostic ; `sd_bk_archive` mise à part, `sd_bk_run` sur ses sorties) | 30 697 | 7 |
| `station-reseau` (surveillance, SNMP, authentification, API, alertes, trames, courriel, hub) | 184 300 | 7 |
| `station-socle` (socle : configuration, enregistrements, garde, etc. ; `st_garde_oubli` sur ses sorties) | 746 437 | 8 |
| `station-majour` (mises à jour : programme, mise à jour manuelle, firmware, travaux des récepteurs, Unicore) | 82 556 | 8 |

Les neuf oracles de la Station sont figés. Les sept premiers ont été rejoués sans écart avec
gcc-14 et avec clang-18, sans cargo dans le PATH, et sous ASan et UBSan (17/12/2026) ; le rejeu
complet des neuf est décrit à l'étape 8 de `c_port/docs/station-sortie-du-rust.md`. Le diagnostic
se rejoue sous `station-diag/tests/mesure-fixe.sh` avec le faux rclone des sauvegardes, comme son
essai.

## Fichiers lus par les générateurs

Le générateur C refait les entrées de l'oracle à partir des mêmes fichiers que lui. Leurs SHA-256
sont dans `<oracle>.lus` ; le rejeu refuse de commencer si l'un d'eux a changé.

Socle (`station-socle.lus`) :

- lus en place dans le dépôt : `deploy/station/station.example.toml` et
  `crates/gnss-engine/tests/data/tlsg-galileo-extrait.rnx` (station EUREF publique ; gnss-engine
  reste quand la Station Rust part) ;
- `station/tests/gel-socle/` : textes recopiés de l'oracle (`chaines-brutes.txt`, `generique.txt`,
  `ign-calcul-gnss-en-ligne.txt`, `rtklib.pos`), `gzip-flate2.bin` et
  `station-master-quatre-recepteurs.toml` (configuration d'essai d'édition Master à quatre
  récepteurs, entièrement fictive, lue aussi par l'oracle Rust : étape 9).

La liste d'hôtes de `m_garde.rs` (adresses en 127.0.0.x, noms neutres depuis l'étape 9) est
recopiée dans `station/tests/g_station7.c` : plus rien n'est lu dans `c_port/oracle-station`.

`gzip-flate2.bin` (2 823 octets, SHA-256
`c822ee959625056f44da27d618730052489f2b12e42cb01fd304e90139cadcb0`) : les membres gzip de contenu
fixe de `m_records.rs` (texte d'essai, « premier », « second », vide, octets hors UTF-8, 500 000 et
500 001 fins de ligne, CRINEX d'essai, « x »), compressés par flate2 au niveau 6 et extraits une
fois du corpus Rust du socle (chaque membre trouvé à l'identique dans tous les cas qui le portent ;
format : `nom longueur\n` puis les octets et une fin de ligne). Depuis le port C du deflate de
miniz_oxide (`station-majour/tests/g_mz_deflate.c`), chacun de ces neuf membres est aussi refait au
bit près par le C au niveau 6 (vérifié le 17/12/2026) : l'artefact pourra être remplacé par un
calcul quand le générateur du socle utilisera ce deflate.

Mises à jour (`station-majour.lus`) :

- `station-majour/tests/gel-majour/faux-exe.bin` (16 288 octets, SHA-256
  `6cfb7db91793a493d350d1a054760832bf17e8ac4b08b33f5251d313142e2115`) : le faux exécutable que
  l'oracle compile et place dans les archives de mise à jour manuelle, extrait du corpus Rust. Il
  dépend du compilateur : `cc -O1 -o faux faux.c` le refait à l'identique avec gcc 13.3.0
  d'Ubuntu 24.04 sur x86_64, pas forcément ailleurs ; c'est pourquoi il est figé et non recompilé
  au rejeu ;
- `station-majour/tests/gel-majour/faux.c` : sa source, recopiée de l'oracle.

Les archives `.tar.gz` de la mise à jour manuelle sont compressées par le port C du deflate de
miniz_oxide 0.9.1 (`g_mz_deflate.c`, sous licence MIT, inscrit à `THIRD_PARTY.md`), qui rend les
mêmes octets que flate2 aux niveaux 0, 1, 6 et 9.

## Horloge figée des travaux des récepteurs

La famille `rxjob` de l'oracle des mises à jour lit l'heure (dates des travaux en attente). Au gel
comme au rejeu, elle tourne sous libfaketime à l'instant `2026-12-17 12:30:00` UTC
(`FAKETIME_DONT_FAKE_MONOTONIC=1`, `TZ=UTC`), et le générateur C prend le même instant. Les autres
familles tournent sous l'horloge réelle : l'oracle est donc joué en trois morceaux
(`station/gel_oracles.sh`).

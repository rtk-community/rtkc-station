# Station C : liste des antennes de l'IGS (`station-antennes/`)

Propre à la Station C23, sans équivalent Rust (aucune fonction nouvelle en Rust pendant la
migration). L'IGS demande que l'utilisateur ait toujours la **dernière** version de son fichier
d'antennes (`igs20.atx`, raccourci vers la dernière édition, par exemple `igs20_2447.atx`) et
suggère de le télécharger depuis son site après l'installation. La Station ne livre donc pas
d'extrait : elle sait lire le fichier ANTEX lui-même.

## Lecture ANTEX (`src/st_antex.c`, `include/station/st_antex.h`)

- `st_atx_lire` : noms des antennes de récepteur (type et radôme, colonnes 1 à 20 de
  `TYPE / SERIAL NO`) et décalage G01 (nord, est, haut, en mm), **avec les règles de
  `tools/antennes_igs.py`** : antennes avec un numéro de série (calibrations individuelles) et
  antennes de satellite (`BLOCK`, `GLONASS`, `BEIDOU`, `GALILEO`, `QZSS`, `IRNSS`) écartées,
  premier décalage G01 gardé pour un nom vu plusieurs fois, même découpe des lignes et des blancs
  que Python (`decode('ascii', 'replace')`, `splitlines`, `strip`, `split`).
- Écarts voulus, plus stricts, comptés à part : un nom hors ASCII imprimable est écarté ; un
  nombre que Python lit mais qui n'est pas décimal (`inf`, `nan`, `1_0`) ou qui est infini fait
  refuser le fichier ; 20 000 noms au plus ; 64 Mio au plus (`igs20.atx` fait environ 20 Mio).
- Différence de contenu, pas d'écart : le C garde aussi les antennes génériques **sans** G01 (le
  nom reste utile au hub ; Python ne les garde pas, faute de décalage), marquées `g01 = false`.
- `st_atx_verifier` : format reconnu ou refusé. Première ligne `ANTEX VERSION / SYST`, version
  1.x ou 2.x, `END OF HEADER` avant la première antenne, chaque `START OF ANTENNA` fermé par
  `END OF ANTENNA` (un fichier coupé au milieu d'une antenne est refusé), au moins une antenne
  de récepteur. L'édition (`igs20_2447`) est cherchée dans les lignes de l'en-tête.
- Entrée extérieure : lue sans copie, octets quelconques (NUL compris), mémoire bornée par le
  nombre de noms, aucune allocation par ligne.

### ANTEX 2.0

La notice du format 2.0 (https://files.igs.org/pub/data/format/antex20.pdf) **n'a pas pu être
lue** depuis la machine de travail (site de l'IGS injoignable par le réseau de la session). La
lecture du 2.0 suppose que les étiquettes des colonnes 61 à 80 (`ANTEX VERSION / SYST`,
`END OF HEADER`, `START OF ANTENNA`, `TYPE / SERIAL NO`, `START OF FREQUENCY`,
`NORTH / EAST / UP`, `END OF ANTENNA`) et les colonnes du nom gardent leur place du 1.4 ; elle est
essayée sur des fichiers fabriqués ainsi. **À vérifier** sur la notice et sur un vrai fichier 2.0
dès qu'il sera publié. Si le 2.0 renomme les fréquences (G01), les noms restent lus, seul le
décalage G01 manque (`g01 = false`).

## Téléchargement (`src/st_antennes.c`, `src/st_api_antennes.inc`, `include/station/st_antennes.h`)

**Éteint par défaut : aucun contact extérieur.** Il s'allume à l'installation (question de
`deploy/station/install.sh`, réponse par défaut « non » ; `--antennes-igs oui|non`,
`--antennes-adresse <url>`), dans la page de réglages (Réglages › Station › Liste des antennes de
l'IGS) ou dans le fichier de réglage.

- **Réglage** : `antennes.toml`, dans le dossier de la configuration (à côté de `station.toml`,
  `/etc/rtkc-station/` en service), écrit par l'installateur puis par la page :
  `telechargement = true|false` et `adresse = "…"` (défaut
  `https://files.igs.org/pub/station/general/igs20.atx`). Fichier à part parce que `station.toml`
  est partagé avec la Station Rust, qui refuse toute clé inconnue (et le retour à RTKBase ou à la
  Station Rust doit rester possible). Un fichier illisible, une clé inconnue ou une adresse
  refusée : éteint, signalé au journal.
- **Adresse** : `http://` ou `https://` seulement, 512 caractères au plus, ASCII visible sans
  espace, hôte présent, ni identifiant ni mot de passe, ni `#` ; normalisée (WHATWG). Bouton
  « Revenir à l'adresse par défaut ».
- **Téléchargement** : au plus 64 Mio, 10 min, 5 redirections (jamais de `https` vers `http`),
  certificats vérifiés. Le fichier reçu doit passer `st_atx_verifier` ; sinon la liste en service
  reste et l'erreur est montrée (« le serveur répond 404 », « fichier incomplet… », « ce n'est pas
  un fichier ANTEX… », « trop gros », certificat inconnu…). Rien n'est retenté de lui-même :
  bouton « Mettre à jour maintenant », ou au démarrage quand c'est allumé sans liste.
- **Liste en service** : `antennes-igs.json` (même dossier) : source (IGS), adresse, édition
  (`igs20_2447`, tirée de l'en-tête, sinon de l'adresse finale), version ANTEX, SHA-256, taille,
  date, noms et décalages G01. Le fichier ANTEX lui-même n'est pas gardé.
- **API** : `GET /api/antennes` (réglage, état, fichier), `GET /api/antennes/liste` (404
  `antennes_absentes` sans liste), `POST /api/antennes/reglages` (connexion exigée ;
  `telechargement`, `adresse`, `adresse_defaut`), `POST /api/antennes/mettre-a-jour` (202, 409
  éteint ou déjà en cours). Chaque changement de réglage est noté au journal des états.
- **Page** (`crates/station-core/src/ui/settings.js`, servie à l'identique par le Rust et le C) :
  la liste des noms vient du fichier téléchargé ; sans fichier, saisie libre comme avant et le
  message « Liste des antennes de l'IGS non téléchargée : lien … (source : IGS) ». La Station
  Rust ne répond pas à `/api/antennes` : la page reste alors en saisie libre, sans bloc de
  réglage.

## Preuves

| Cible | Ce qui est vérifié |
|---|---|
| `make test-station-antennes` | 187 vérifications unitaires (`tests/t_antex.c`) : 1.4 et 2.0 avec `\n`, `\r\n`, `\r` ; individuelles, satellites, doublons, sans G01 ; refus (pas un ANTEX, page 404, version 3.0, en-tête incomplet, tronqué au milieu d'une antenne ou d'une ligne, aucune antenne) ; nombres (formes acceptées et refusées comme Python, écarts stricts) ; fins de ligne `\v \f \x1c \x1d \x1e`, blancs `\t \x1f`, octets hors ASCII et NUL ; état de Python après `END OF ANTENNA` ; édition ; bornes. Puis `banc/compare_py.py` : 20 001 fichiers (le fichier ANTEX d'essai `tests/donnees/antenne-fictive.atx`, même forme que l'extrait NGS du poste d’essai retiré, valeurs inventées, puis fichiers fabriqués bien formés, altérés et quelconques, graine fixe) comparés à `tools/antennes_igs.py` : 0 écart |
| `make test-station-antennes` (suite) | 99 vérifications du téléchargement (`tests/t_antennes.c` : adresses acceptées et refusées, `antennes.toml`, traitement d'un fichier reçu, état, réglages, journal) ; puis `banc/telechargement.py` : 144 vérifications de l'exécutable C contre de faux serveurs HTTP et HTTPS sur 127.0.0.1, dans un espace réseau sans sortie (éteint par défaut sans aucune connexion, réglages refusés, téléchargement juste et liste identique à `tools/antennes_igs.py`, refus : tronqué, coupé, trop gros, pas un ANTEX, 404, fermé, boucle de redirections, HTTPS vers HTTP, certificat inconnu ; relecture, démarrage, installateur) ; `scripts/test-station-antennes-ui.cjs` pour la page |
| `make normes-station-antennes` | gcc-14 et clang 18, `-std=c23 -Wall -Wextra -Wpedantic -Werror`, essais et comparaison |
| `make asan-station-antennes` | ASan + UBSan (fuites comprises), essais et comparaison |
| `make valgrind-station-antennes` | valgrind (fuites comprises), essais et 2 001 fichiers |
| `make fuzz-station-antennes` | libFuzzer (`fuzz/fz_antennes.c`) : `fz_atx`, invariants de la liste (triée, distincte, ASCII imprimable, 20 caractères, décalages finis) ; `fz_ant`, `antennes.toml` (lecture, aller-retour), état JSON, adresses (normalisation stable), réglages et traitement d'un fichier reçu |

Pas d'oracle Rust (fonction propre au C) : la référence est `tools/antennes_igs.py`, qui a produit
l'ancien extrait `antennes-igs.js`. Aucune donnée de l'IGS n'est dans le dépôt ni téléchargée par
les essais (127.0.0.1 seulement). Pas essayé : le vrai `igs20.atx` de l'IGS et le comportement
réel de files.igs.org (redirections, en-têtes).

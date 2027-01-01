# Station C : position de la base calculée (`station-position/`)

But : calculer la position de la base sur la Station, avec 24 h de ses mesures et des données précises
publiques, sans hub. La page le lance ; la même commande peut se lancer à la main, sur des fichiers déjà là :

    rtkc-station --calculer-position <dossier>

Elle lit `<dossier>/demande.json` et écrit `<dossier>/resultat.json`. Elle ne lit aucun réglage, n'ouvre
aucune connexion et ne change rien à la Station. Appliquer un résultat est un geste à part, dans la page.

Propre à la Station C23, sans équivalent Rust. En-tête : `include/station/st_calcul.h`. Le calcul et la
règle qui le juge sont les **sources communes au hub et à la Station**, `c_port/leve` : elles se corrigent
au hub, et se recopient par `tools/socle_hub.py`.

## Le service, l'API et la page

`src/sp_service.c` (`include/station/st_service.h`) : au clic, la Station attend la journée de 24 h
(sortie RINEX quotidienne à 30 s), télécharge les données précises (`sp_produits.c`, rien sans ce clic),
lance la commande ci-dessous à part, puis fait vérifier le résultat par PRIDE PPP-AR s'il est installé et
allumé (`sp_second.c` prépare ses fichiers, `station-pride` le lance). L'état est gardé dans
`<dossier de la Station>/position/` (`sp_etat.c`). La diffusion passe avant : calcul arrêté et remis.

| Route | Rôle |
| --- | --- |
| `GET /api/position/calcul` | état, résultat, contrôle ; coordonnées seulement avec la connexion |
| `POST /api/position/calcul/lancer` | `{"pipeline","jour"?,"final"?,"antenne_en_place"?}` |
| `POST /api/position/calcul/arreter` | `{}` |
| `POST /api/position/calcul/pride` | `{"allume"}` : allumé d'origine |

| `POST /api/position/calcul/appliquer` | `{"id","final"?,"antenne_immobile","confirm"?}` |
| `POST /api/position/calcul/remettre` | `{"id"}` : l'ancienne position |

La carte est dans Réglages (`vigie/calcul-position.js`). **Dans la version publiée, rien ne s'applique**
(`ST_LEVE_NIVEAU` 3 : ni bouton ni route) tant que l'épreuve n'est pas réussie. `ST_PRIDE_EPROUVE`
(0) va avec lui : les deux basculent ensemble après l'épreuve du seuil, sinon rien ne se construit.
Le calcul demande `STATION_OOM=continue` (unité systemd) ; sans elle la page le dit.

Pas encore fait : « enregistrer 24 h puis arrêter », position autonome d'une base neuve.

## Surveillance (`src/sp_veille.c`)

Une seconde file du même service, dans `position/surveillance/`. La veille est mise de côté dans
`extraits/` : un **extrait à 30 s compressé** (`sp_extrait.c`, environ 2 Mo par jour même si l'enregistrement
est à 1 s), 30 jours et 200 Mo au plus, soumis à la réserve de carte pleine, pour survivre à la purge des
enregistrements, puis calculée 14 jours
plus tard avec les données définitives (2 jours avec les rapides). La suite (`suite.json`, 120 jours) repart de
zéro quand l'antenne, sa hauteur ou le récepteur changent. Le calcul à la main lit le même extrait : tout enregistrement quotidien dont le pas divise 30 s convient. Un
fichier Hatanaka de plus de 192 Mo décompressés n'est pas extrait.

**Aucun mouvement n'est signalé** : les seuils sont
dans `docs/pride/protocole-surveillance.md` et pas encore choisis. Rien n'est envoyé au hub. Volume mesuré le
31/12/2026 : 6,0 Mo par jour (définitives, gzip), 29,2 Mo (rapides, non compressées), table d'antennes 7,8 Mo
tous les 60 jours.

Les fichiers enregistrés pendant un secours portent la marque `user.rtkc.voisine` (station) : leur journée
n'est pas retenue. Pas encore fait : l'avis unique sur l'Accueil, la correction du mouvement des plaques.

## Ce que fait la commande

**Limites du processus de calcul** (`src/sp_limites.c`). Le calcul se fera dans un processus à part, qui
passe après la diffusion : priorité 19, `SCHED_IDLE`, disque « idle », 320 Mio d’espace d’adresses, aucun
fichier « core », fichiers de 256 Mio au plus, premier arrêté si la mémoire manque. Les priorités sont demandées
au système. Un refus de priorité n’interrompt pas la commande et ne figure pas dans le résultat.
La commande exige 256 Mio disponibles au départ et s’arrête si elle ne peut pas borner la mémoire.
La mémoire libre est la plus petite de `MemAvailable` et de la place restante du groupe (cgroup v2) et de
ses parents : elle est donc juste aussi dans un conteneur dont la mémoire est limitée. Un groupe illisible
ne compte pas. Le cache de fichiers inactif du groupe (`inactive_file`) n'est pas compté comme pris : le
noyau le rend quand il le faut. Pas encore essayé dans un vrai conteneur limité.

**Préparation des fichiers** (`src/sp_prepare.c`). Lus ligne à ligne, compressés ou non, tailles
bornées. Le fichier préparé n'existe que si tous ses contrôles sont bons.

| Fichier | Préparation | Contrôles |
| --- | --- | --- |
| Mesures | RINEX 3 ou 4, Hatanaka décompressé ; GPS et Galileo du jour des données précises (temps GPS), événements conservés | version, type, en-tête complet, au moins une époque |
| Table d'antennes | satellites GPS et Galileo, antenne déclarée avec son radôme et sans radôme | antenne trouvée par le moteur ; bandes étalonnées et centre de phase L1 rendus |
| Orbites | recopiées | jour, `EOF`, 97 % des dates |
| Horloges | satellites GPS et Galileo | jour, dates jusqu'à 23:59:30 |
| Biais | recopiés | jour, `%=ENDBIA` |
| Ensemble | | même centre (AIUB et COD sont le même) ; 24 GPS et 20 Galileo ; au plus 2 satellites sans antenne, sauf si la table vient d'être reprise |

La réduction ne change rien pour le moteur : l'essai compare ce qu'il lit dans la table entière et dans
la table réduite, et dans les horloges entières et réduites.

**Demande et résultat** (`src/sp_echange.c`). `demande.json` est lue strictement : toutes les clés du
contrat, aucune autre, aucune en double, 16 Kio au plus, noms de fichiers simples. `resultat.json` est
écrit d'un coup. Les champs du calcul y entrent par une fonction donnée par l'appelant (`st_calc_avis`) ;
elle n'est jamais appelée pour un résultat refusé, qui ne porte donc aucune coordonnée. À la lecture, une
raison absente de la liste du jugement vaut un refus, et les coordonnées sont retirées. `galileo_non_utilise`
est une information, pas une raison : une base en E1/E5b se calcule en GPS seul, elle n'est pas refusée.

`table_reprise` dit que la table d'antennes vient d'être reprise : elle n'est alors pas redemandée. Une
erreur est une ligne « mot : texte », où le mot est celui de `st_prep_code` (`demande_invalide` pour la
demande), sans valeur reçue ni chemin.

| Sortie | Sens |
| --- | --- |
| 0 | verdict rendu, refus compris |
| 1 | autre panne |
| 2 | demande ou fichier illisible |
| 3 | produits inutilisables, à reprendre |
| 4 | limite non posée, mémoire insuffisante ou panne de stockage signalée pendant le calcul |

Mots qui commencent une ligne d'erreur, liste fermée : ceux de `st_prep_code`, `demande_invalide`,
`limite_refusee`, `calcul_impossible`, `famille_produits`, `resultat_non_ecrit`.

**Calcul et jugement** (`src/sp_calcul.c`). GPS + Galileo, GPS seul, puis les deux moitiés de la journée,
l'un après l'autre dans le même processus. La règle commune rend le verdict et les raisons, d'une liste
fermée ; la Station y ajoute ce qu'elle seule sait : base voisine, position autonome, antenne confirmée.
Le résultat porte le bas de l'antenne (`arp`) en ITRF2020 et, en Europe, en ETRF2000, à la date des
mesures ; `repere` nomme celui à employer. Le centre de phase n'est jamais donné comme position.

- **Refusé** : aucune coordonnée, ni celle de la demande.
- **Sans position** : si les mesures suffisent à refuser la journée (une seule fréquence, trop courte), le
  résultat est ce refus. Sinon, sortie 1.
- **Antenne absente, nulle ou inconnue** : refusé tout de suite, sans calcul.
- **Antenne différente**. Une série lue différente ou un écart de hauteur de plus de 0,1 mm
  entraîne le refus `antenna_differs_from_file` sans confirmation explicite. Les valeurs lues
  et les deux différences figurent dans `mesures_n`. Une valeur absente reste nulle.
- **Produits**. Le résultat indique le centre lu. Si la famille reconnue diffère de la demande,
  la commande s’arrête avec le code 3. Une famille non reconnue reste `unknown`.
  `satellites_with_antenna` compte les satellites avec étalonnage dans le calcul principal.
- **Reprise**. Réserver un dossier à chaque calcul. Après une interruption, le prochain lancement
  retire l’ancien résultat et les fichiers ordinaires et liens de `prepare/` avant de lire la demande.
  Un sous-dossier ou un fichier spécial interrompt la reprise. La relecture vérifie l’identifiant
  et le jour contre la demande présente.

## Mesuré

Les relevés antérieurs sur trois journées publiques donnent 131, 158 et 191 Mio de
mémoire résidente de pointe avec glibc. Les deux journées également mesurées avec musl
sur x86-64 donnent 100 et 138 Mio. Ces chiffres précèdent le tri des constellations.
Ils ne bornent pas tous les fichiers acceptés. Une journée simulée avec des horloges
espacées de cinq minutes demande moins de mémoire.

Pour refaire une mesure simulée à 30 secondes, lancer
`sh station-position/banc/journee.sh <dossier de construction> <dossier> 30`.
La concordance avec un autre programme ne prouve pas la justesse de la position.

Sur ARM 32 bits sans VFPv4, le calcul conserve la multiplication-addition logicielle,
qui peut prendre beaucoup plus de temps.

## Pas vérifié

- La consommation après filtrage sur ces mêmes fichiers publics.
- Raspberry Pi 32 et 64 bits : ni durée, ni mémoire, ni égalité des résultats avec un PC.
- Les contours de la zone européenne et de la métropole sont simplifiés, un peu en deçà des frontières : tout
  près d'elles, le nom donné est le plus large, qui reste vrai.

## Essais

`make test-station-position` (dont `banc/service.py` : le service de bout en bout, fichiers fabriqués,
serveur sur 127.0.0.1, faux calcul et faux PRIDE), puis `normes-`, `asan-`, `valgrind-` et `fuzz-station-position`. La mémoire
bornée s'essaie seulement hors AddressSanitizer et valgrind, qui en demandent beaucoup eux-mêmes. Réponse
attendue du calcul et sa provenance : `tests/ref/`. `banc/leve_seul.c` fabrique la journée simulée, et refait
le calcul par les seules sources communes.

## Envoi au hub (contrat 24)

`src/sp_envoi.c` : la position appliquée (après le contrôle de position et la déclaration `reference-change`) et
chaque journée de la surveillance, gardées dans `position/envoi.json` avec leur clé d'idempotence. Rien n'est
créé par une Station construite en lecture seule (`ST_LEVE_NIVEAU` > 2), et rien ne part sans appairage. Essais :
`banc/envoi.py` (faux hub : hub d'avant, 429, 503, coupure, refus) et `banc/appliquer.py` (Station entière).
La surveillance annonce toujours `not_enough` : les seuils de mouvement ne sont pas encore choisis.

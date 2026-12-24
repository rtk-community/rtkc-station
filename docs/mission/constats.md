<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Constats revalidés (lot ST0)

Révision : `main` à `6d357eec0853bfa2176f1065b59f427323d912d6`, identique à la révision de
l'audit. Tous les essais cités sont faits dans un conteneur Linux x86_64, avec des faux
récepteurs et des faux casters sur 127.0.0.1 : **aucun matériel réel**.

> **Mise à jour.** Depuis cet examen, `main` a reçu deux changements : le rafraîchissement partiel
> de la page Accueil (PR #5) et la mise à jour du README (PR #6). Les constats A1 (README) et A9
> (rafraîchissement) sont donc à revoir sur la révision actuelle ; les autres ne touchent pas ces
> fichiers.
>
> Constat A2 : depuis cet examen, les scripts d'installation vérifient la signature de
> `SHA256SUMS` avant d'installer un paquet publié, et le flux de publication signe
> ([`docs/publication.md`](../publication.md)). `install.sh` cherche désormais l'étiquette
> `v<version>`, celle que crée le flux, et non plus `station-v<version>`. La clé de publication est
> en service depuis le 23 décembre 2026, et la version candidate 1.0.0-rc.1, signée, est publiée
> depuis ce jour : la ligne A2 du tableau décrit l'état à la révision de l'examen, plus l'état
> actuel. Il reste vrai qu'il n'y a pas de version définitive : sans `--version`, `install.sh`
> ne trouve rien.

Classement : **PROUVÉ** (le défaut existe dans la version actuelle) · **CORRIGÉ** (corrigé dans
`main` depuis l'audit) · **FAUX** (le constat ne correspond pas à la version actuelle) · **À
CONFIRMER** (preuve incomplète ou dépendance indisponible).

## 1. Constats de l'audit

| N° | Constat | Classement | Preuve | Niveau |
| --- | --- | --- | --- | --- |
| A1 | Le README parle encore de « Station / Master » alors qu'il n'y a plus qu'une Station | **PROUVÉ** | `README.md` lignes 33–55 (FR) et 233–253 (EN) : « Deux éditions… deux programmes » ; même discours dans `CHANGELOG.md` (« Deux éditions ») et dans `install.sh` (question « 1 Station / 2 Master », `--edition`). Les fiches `docs/guides/fonction-station-simple-pro.md` et `docs/exploitation/station-unique.md` décrivent encore deux **modes** avec des limites. Le programme, lui, n'a ni édition ni mode : `rtkc-station --check` accepte 4 chaînes × 4 casters avec `mode = "simple"` (clé ignorée) et `rtkc-station-master` est une copie octet pour octet | lu dans le code + essai |
| A2 | Pas de première version publiée (Release, binaires aarch64/x86_64 signés) | **PROUVÉ** | API GitHub du dépôt : 0 Release, 0 étiquette. `install.sh` cherche `releases/latest` puis `station-v<version>` : l'installation en ligne échoue aujourd'hui (seules `--binary` et `--from-source` passent). Le paquet n'est contrôlé que par un `SHA256SUMS` pris au même endroit (intégrité, pas authenticité) ; la signature n'est exigée que pour les mises à jour poussées par le hub ou déposées dans la page | lu dans le code + API GitHub |
| A3 | Pas de sauvegarde ni de restauration dans l'interface | **FAUX** (à nuancer) | La page **Système › Sauvegardes** crée une copie de la configuration (`POST /api/vigie/sauvegarde`), la télécharge, montre ce qui changerait (`/api/settings/copy-diff`) et la **restaure** (`/api/settings/apply`, `config_restore`) ; **Réglages › Avancé** exporte et importe les réglages (`/api/vigie/settings/{export,import}`). Ce qui manque : la restauration **complète** (identité de la Station, secrets) d'une sauvegarde chiffrée ne se fait qu'en ligne de commande (`--restore-backup`, clé privée hors de la Station, choix voulu) et vers un dossier à part ; aucun parcours « machine neuve » guidé. Parcours non essayé dans un navigateur ici | lu dans le code |
| A4 | Unicore en format propriétaire brut non pris en charge (à dire clairement) | **PROUVÉ** | Aucun décodeur du binaire Unicore dans `c_port/engine/src` ni `c_port/station*/src` (seuls UBX et SBF sont convertis). Le README ne le dit qu'en passant, dans la reprise RTKBase (ligne 118) ; aucune liste des formats acceptés par récepteur | lu dans le code |
| A5 | Pas de tableau « essayé sur vrai récepteur » | **PROUVÉ** | Ni le README ni `docs/` ne contiennent de matrice de compatibilité ; les profils de `--print-profile` disent « relecture avant tout essai sur un vrai récepteur » et le protocole Unicore de mise à jour est « à confirmer sur le banc ». Première matrice : `matrice-materiels.md` | lu dans le code |
| A6 | Choix des messages RTCM par caster trop compliqué (listes de numéros au lieu de cases) | **PROUVÉ** | `c_port/station-reseau/vigie/reglages.js` ligne 285 : champs texte `drop_types` / `keep_types` (numéros séparés par des virgules), sans liste de cases ni aide par type | lu dans le code |
| A7 | L'interface ne dit pas pourquoi une 1005 manque | **CORRIGÉ** (la page **État › Liaisons** et `/api/vigie/rtcm` disent si la position part, et sinon pourquoi ; prouvé par `make -C c_port essai-position-base`, faux récepteurs et faux casters) | Avant la correction, essai `parcours_minimal.py` (profil S1) : la destination `ESSAI3`, réglée avec `keep_types` sans 1005, ne reçoit **aucune** 1005 alors que `ESSAI1` et `ESSAI2` en reçoivent (injectées depuis la position déclarée). Dans `/api/status`, la sortie `ESSAI3` est `connected`, sans aucun champ qui signale l'absence de 1005 ni sa cause (le compteur `filtered` est celui du filtre de la chaîne, resté à 0). Dans un navigateur (Chrome piloté par Playwright), la page **État › Liaisons** montre `ESSAI3 — Diffuse`, sans mention de la 1005 absente | essai (API et page) |
| A8 | « Position inconnue » affichée alors que la position est déclarée | **PROUVÉ** (cas d'un visiteur sans session) | Essai : `/api/position` sans session rend `"declared": true, "llh": null, "ecef": null` ; avec une session ouverte, il rend les coordonnées. La page Accueil (`accueil.js`, fonction `degres`, ligne 422) affiche alors « inconnue » pour la latitude, la longitude et la hauteur. Cause : les coordonnées précises sont réservées aux sessions ouvertes (`st_position.c`, `precise`), mais le texte dit « inconnue » au lieu de « masquée, connectez-vous ». Vu dans un navigateur (Chrome, Playwright) : « Latitude inconnue, Longitude inconnue, Hauteur sur l'ellipsoïde inconnue », et la carte du ciel annonce « il faut les éphémérides et la position de la base » | essai (API et page) + lu dans le code |
| A9 | Le rafraîchissement faisait sauter la page | **PROUVÉ** sur `main` ; correction proposée **non fusionnée** | Sur `main`, `coquille.js` (`rendre`, ligne 208) remplace tout le contenu de la page (`innerHTML`) à chaque rafraîchissement. La PR #5 (branche `rendu-partiel`, commit `bc3917e`, 8 fichiers) passe à un rendu partiel ; ses contrôles CI sont au vert ; elle n'est pas fusionnée. À revérifier dans un navigateur après fusion | lu dans le code |

## 2. Constats nouveaux

| N° | Constat | Classement | Preuve | Niveau |
| --- | --- | --- | --- | --- |
| N1 | **L'âge des données livrées à une destination lente n'est pas borné**, et l'état affiché reste « connecté » sans retard signalé | **PROUVÉ** | Essai `parcours_minimal.py --scenario lent` (voir `mesures-initiales.md`) : un caster qui lit 64 octets/s reçoit des trames de plus en plus vieilles (≈ 54 s de retard de plus par minute ; 1 096 s, soit plus de 18 minutes, à la 19e minute) ; même chose pour un client lent du serveur TCP local (1 090 s). Pendant ce temps `/api/status` montre la sortie `connected`, `lagged_frames: 0`, et `frames_sent` égal à celui d'une sortie normale : la Station compte comme « envoyé » ce qui est remis au système, pas ce qui est reçu. Chemin : `st_chaines.c` `src_write` / `src_drained` / `src_pump` (sources NTRIP) et `cl_pump` / `cl_write_done` (clients locaux). Les autres sorties restent fraîches (isolement correct) | essai |
| N2 | Un programme construit par `make` annonce la version `0.1.0`, alors que `c_port/station/VERSION` et le journal des modifications disent `1.0.0` | **PROUVÉ** (choix documenté pour les preuves de parité, mais source de confusion) | `/api/status` → `"version": "0.1.0"` ; journal « RTKC Station 0.1.0 ». Seul `construire.sh` donne `1.0.0`. Les outils cités pour relever le numéro (`tools/paquet/*`) sont absents du dépôt | essai + lu |
| N3 | `install.sh`, lancé en root, télécharge et exécute l'outil de pare-feu depuis la branche `main` d'un autre dépôt, sans version ni empreinte | **PROUVÉ** (risque de chaîne d'approvisionnement) | `deploy/station/install.sh` lignes 1035–1046 : `fetch https://github.com/rtk-community/rtkc-hub/raw/main/deploy/pare-feu/rtkc-pare-feu` puis `python3 "$FW_TOOL" … installer`. Le chemin local `deploy/pare-feu/` n'existe pas dans ce dépôt, donc le téléchargement a toujours lieu | lu dans le code |
| N4 | Des documents citent des fichiers absents de ce dépôt | **PROUVÉ** | `deploy/docker/station.Dockerfile` (cité par le lanceur et par `INSTALL.md` comme « prévu »), `tools/paquet/*`, `crates/station-core/*`, `docs/manuel/*`, `docs/migration-c/*`, `deploy/pare-feu/*` | lu |
| N5 | `INSTALL.md` dit que « le script du dépôt vise encore une ancienne adresse » | **PROUVÉ** (texte périmé) | `install.sh` lignes 69–70 vise déjà les Releases de ce dépôt | lu |
| N6 | `station.example.toml` dit « la station n'envoie aucune commande au récepteur » | **PROUVÉ** (à préciser) | Vrai en service ; faux sur action explicite : `--apply-profile`, `--upgrade-firmware`, `/api/setup/receiver/apply`, `/api/maintenance/firmware` envoient des commandes (avec aperçu et confirmation) | lu |
| N7 | Le contrôle du mot de passe de la page (PBKDF2, 100 000 itérations) est calculé dans l'unique boucle du programme : pendant ce calcul, plus aucune trame n'est relayée | **À CONFIRMER** sur Raspberry Pi | `include/station/st_uiauth.h` ligne 28, `station-reseau/src/st_uiauth.c` lignes 179 et 269 ; un seul fil d'exécution observé. Essai : une tentative de connexion refusée dure ≈ 35–55 ms sur ce PC chargé ; sous valgrind, la création du mot de passe a retardé toutes les sorties de ≈ 3,9 s. Effet à mesurer sur le matériel de référence (une tentative toutes les quelques secondes suffirait à dégrader le retard p99) | essai + lu dans le code |
| N8 | La mémoire du processus monte d'environ 2,2 Mio en 10 minutes en S1 | **À CONFIRMER** (pas de fuite démontrée) | Mesure reproductible sur trois lancements ; sur 20 minutes, montée à 13,0 Mio puis retour à 11,6 Mio ; valgrind : aucun bloc perdu après 90 s. À suivre sur l'endurance de 72 h | essai |
| N9 | Les essais du module OSNMA ne sont lancés ni par `make test` ni par la CI | **PROUVÉ** | `c_port/Makefile` n'inclut pas `station-osnma/osnma.mk` (aucune mention d'`osnma` dans le Makefile ni dans `.github/`), alors que la route `/api/osnma` est compilée dans la Station (`st_api.c` ligne 3535). Lancés à la main dans ce lot, ils passent : 81 + 1 872 vérifications unitaires, banc de bout en bout 100 vérifications, 0 écart. Normes, ASan, valgrind et fuzz de ce module ne sont donc jamais exécutés par la CI | lu + essai |

## 3. Ce qui a été vérifié et fonctionne (par essai)

- Construction complète (`make -C c_port all`, gcc-14, sans avertissement) en 30 s.
- Parcours récepteur simulé → Station → faux caster (NTRIP 1 et NTRIP 2) → rover, et serveur TCP
  local : toutes les trames d'observation arrivent, dans l'ordre, octet pour octet, CRC juste.
- 1005 injectée depuis la position déclarée ; 1033 injectée depuis l'antenne déclarée.
- Destination dont le caster est absent : état `retry`, message clair (« connexion impossible…
  Connection refused »), sans effet mesurable sur les autres sorties.
- Station unique : 4 chaînes × 4 destinations acceptées, clé `mode` ignorée.
- Résultats chiffrés et contrôles du dépôt : `mesures-initiales.md` et `reproduire.md`.

## 4. Premier correctif proposé (identifié, pas encore codé)

**Défaut** : constat N1 — aucune borne de fraîcheur sur une sortie lente (STA03, R05 ; cohérence
d'état STA06).

**Ce que montre l'essai** (`parcours_minimal.py --scenario lent`, chiffres dans
`mesures-initiales.md`, partie 2) : la Station écrit une trame à la fois vers chaque destination
et considère la trame « envoyée » dès qu'elle est passée au système. Le système d'exploitation
garde alors, sans limite fixée par la Station, des centaines de kilo-octets en attente dans la
connexion. Une destination qui lit moins vite que le flux reçoit donc des corrections de plus en
plus vieilles (plusieurs minutes), alors que la page et `/api/status` la disent `connected`,
sans trame écartée, avec le même nombre de trames « envoyées » qu'une destination normale. Un
rover derrière ce caster recevrait des corrections périmées présentées comme fraîches. Les
autres sorties ne sont pas touchées (l'isolement, lui, est correct).

*Ajout du 24/12/2026 : la sortie série, non essayée alors, avait le même défaut quand le port est
bloqué ou trop lent. Elle a maintenant la même limite d'âge (`make -C c_port essai-serie-age`).*

**Où** (révision `6d357ee`) :

- `c_port/station-chaines/src/st_chaines.c` lignes 1173–1183 (`src_write` : seul garde-fou, une
  écriture bloquée 15 s), 1201–1210 (`src_drained` : `frames_sent` compté au passage au
  système), 1212–1239 (`src_pump`) ; lignes 1410–1442 et 1467–1500 (`cl_write_done`,
  `cl_pump` : même schéma pour les clients du serveur TCP et du caster local) ;
- `c_port/station-chaines/src/st_ntrip.c` ligne 79 : seule option posée sur la connexion
  (`TCP_NODELAY`) ; ni limite du tampon d'envoi, ni mesure de ce qui reste à envoyer ;
- `bcast_send` (lignes 183–204) borne la file interne en **nombre** de trames (2 048), pas en âge.

**Correction proposée** (à faire dans le lot suivant, avec ses preuves) :

1. dater chaque trame à son entrée dans la file de diffusion ;
2. pour chaque connexion sortante (source NTRIP, client TCP, client du caster local), limiter
   ce que le système garde en attente (option `TCP_NOTSENT_LOWAT` ou tampon d'envoi réduit) et
   relever ce qui n'est pas encore parti ;
3. au-delà d'un âge maximal réglable (valeur par défaut à fixer, par exemple 10 s), écarter les
   trames trop vieilles, puis couper et reprendre la session si le retard persiste, sans jamais
   renvoyer de données périmées après la reprise ;
4. exposer dans `/api/status` et la page l'âge de la plus vieille donnée en attente, les trames
   écartées pour retard et un état « en retard » distinct de « connecté » ;
5. garder la parité avec la Station Rust de référence sur tout le reste (contrôle propre au C,
   comme les autres écarts voulus déjà listés par les preuves).

**Essai qui le montre et qui prouvera la correction** : `make -C c_port essai-parcours-minimal
PARCOURS_SCENARIO=lent PARCOURS_DUREE=600`. Critère de passage proposé : âge maximal livré au
lecteur lent ≤ seuil réglé, état « en retard » visible pendant le défaut, aucune perte ni retard
ajouté sur les autres sorties (retard p99 ≤ 20 ms, comme en S1), reprise propre quand le lecteur
redevient normal.

<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Publier une version de la Station

Cette page dit comment on fabrique les paquets de la Station et comment on en fait une version
GitHub. Elle s'adresse au mainteneur du dépôt. Le paragraphe 5 s'adresse à toute personne qui
télécharge un paquet.

**À retenir : rien ne se publie tout seul.** Le flux automatique fabrique les paquets et prépare
une version **en brouillon**, que le public ne voit pas. Une personne la relit et la publie à la
main.

**Aucune version sans signature.** Les paquets sont signés, et l'installation vérifie la
signature avant d'installer. Sans clé de publication créée et déposée (paragraphe 2), le flux
refuse de créer une version, et les scripts d'installation refusent tout paquet publié. La clé
est déposée depuis le 23 décembre 2026.

**État de la clé de publication :** il est écrit à un seul endroit, la première ligne du
paragraphe 8. La clé y est en service depuis le 23 décembre 2026. Si cette ligne disait
« aucune », aucune version ne pourrait être créée ni installée en ligne.

**État du flux au moment où cette page est écrite :** il a tourné deux fois dans GitHub, le
23 décembre 2026 : un essai à blanc sur `main`, puis l'étiquette `v1.0.0-rc.1`. Cette seconde
fois, il a construit les trois paquets, les a passés d'une tâche à l'autre, a lu les règles de
l'environnement, a signé `SHA256SUMS` avec la clé de publication et a préparé le brouillon. La
version candidate 1.0.0-rc.1 a ensuite été publiée à la main (« pre-release »). La version
candidate suivante est la 1.0.0-rc.2. Avant chaque étiquette, on fait toujours un **essai à
blanc** (paragraphe 4, étape 3).

## 1. Ce que fait le flux, et qui fait quoi

Le flux contrôle aussi les résumés français et anglais avant la construction.
Il signe un manifeste par architecture pour la recherche depuis la Station.

Le flux est le fichier [`.github/workflows/publication.yml`](../.github/workflows/publication.yml).
Il démarre dans deux cas seulement : une étiquette Git `v…` est poussée, ou quelqu'un le lance à
la main dans l'onglet « Actions ». Il ne démarre jamais pour une « pull request ».

| Qui | Fait quoi |
| --- | --- |
| Le mainteneur | prépare les notes et le journal, vérifie que les essais sont verts, pose l'étiquette, relit le brouillon, clique sur « Publier » |
| Le flux, tâche « version » | refuse l'étiquette si elle ne correspond pas à `c_port/station/VERSION`, si les notes manquent, si `CHANGELOG.md` ne cite pas la version, si le commit n'est pas dans `main`, si un texte de licence de `c_port/station-paquet/licences/` manque ou diffère, si la clé publique de publication n'est pas dans le dépôt, si un script d'installation porte une autre clé, si cette page ne cite pas la clé, ou si l'environnement `publication` n'est pas protégé (paragraphe 2, étapes 1 et 2) |
| Le flux, tâche « paquet » (trois fois) | construit le paquet `aarch64`, `armv7` et `x86_64` avec `c_port/station-paquet/construire.sh`, puis le relit : contenu, licences des bibliothèques liées, programme statique de la bonne architecture, qui démarre et annonce le bon numéro |
| Le flux, tâche « brouillon » | relit les règles de l'environnement, calcule `SHA256SUMS`, le signe avec la clé privée (`SHA256SUMS.sig`), vérifie cette signature avec la clé publique du dépôt et avec `install.sh --verifier`, écrit les notes, crée la version GitHub **en brouillon** avec les trois paquets, `SHA256SUMS` et `SHA256SUMS.sig` |
| Le relecteur désigné dans l'environnement `publication` (paragraphe 2) | contrôle l'exécution (paragraphe 4, étape 5), puis donne son accord : sans lui, la tâche « brouillon » ne démarre pas et ne reçoit pas la clé privée |
| Le script d'installation | vérifie la signature de `SHA256SUMS`, puis l'empreinte du paquet, avant d'installer ; refuse un paquet non signé ou mal signé |
| L'utilisateur | peut refaire lui-même cette vérification sur le paquet qu'il a téléchargé (paragraphe 5) |

Les tâches « version » et « paquet » n'ont que le droit de lire le dépôt, et ne voient jamais la
clé privée. Seule la tâche « brouillon » peut écrire et reçoit la clé privée ; elle n'exécute
aucun code de construction, et reprend les paquets dans un dossier à part, avant d'extraire le
dépôt.

**Ce qui garde la clé privée, c'est l'environnement `publication`, pas ce flux.** GitHub remet un
secret d'environnement à toute tâche, de tout fichier de flux, sur toute branche, qui écrit
`environment: publication`. Sans relecteur obligatoire et sans restriction aux étiquettes `v*`,
toute personne qui peut pousser une branche dans le dépôt pourrait donc se faire remettre la clé.
C'est pourquoi les réglages 1 et 2 du paragraphe 2 sont obligatoires, et se font avant de déposer
la clé.

## 2. Réglages à faire une fois dans GitHub

Ces réglages se font une fois, par le responsable du dépôt, **dans cet ordre**. Les deux premiers
sont dans les paramètres de GitHub : ils sont **obligatoires**, et doivent être en place et relus
à l'écran **avant** de déposer la clé privée (étape 4). Les trois suivants créent la clé de
publication : sans eux, aucune version ne peut être créée.

1. **Environnement `publication`** (Settings › Environments › New environment, nom exact
   `publication`). Créez-le vous-même, avant tout lancement du flux : s'il n'existe pas, GitHub
   le crée vide, donc sans aucune protection, au premier lancement. À régler, tout est
   obligatoire :
   - « Required reviewers » : cochez la case et désignez la ou les personnes qui donnent
     l'accord ;
   - « Allow administrators to bypass configured protection rules » : **décochée** ;
   - « Deployment branches and tags » : « Selected branches and tags », puis une seule règle,
     de type « Tag », avec le motif `v*`. Aucune branche.

   Si vous êtes seul à tenir le dépôt, désignez-vous vous-même comme relecteur et laissez
   « Prevent self-review » décochée : sinon vous ne pourriez plus donner l'accord à votre propre
   étiquette, et la publication resterait bloquée. C'est une limite à connaître : l'accord
   protège alors contre un flux lancé à votre insu, pas contre une erreur de votre part. Dès
   qu'une deuxième personne de confiance tient le dépôt, désignez-la et cochez
   « Prevent self-review ».

   Le flux relit ces règles dans GitHub avant de construire, puis juste avant de signer
   (`tools/environnement_publication.py`), et s'arrête si l'une manque. Ce contrôle sert à voir
   un oubli. Il ne remplace pas les règles : un autre fichier de flux ne le lancerait pas.
2. **Protection des étiquettes `v*`** (Settings › Rules › Rulesets, cible « tags », motif
   `v*`) : création réservée aux mainteneurs, suppression et déplacement interdits. Obligatoire
   aussi : sans elle, toute personne qui peut écrire dans le dépôt peut pousser une étiquette
   `v…` sur un commit de son choix, et il ne resterait que l'accord du relecteur.
3. **Créer la clé de publication.** À faire par le responsable, seul, sur son propre
   ordinateur, dans un terminal. **Jamais dans une conversation avec un assistant, jamais dans
   un message, jamais dans un journal ni une capture d'écran** : une clé privée qui a été
   affichée ou copiée ailleurs est à considérer comme perdue.

   Il faut une machine Linux (ou WSL sous Windows) avec OpenSSL 3. Vérifiez d'abord :

   ```sh
   openssl version
   ```

   La réponse doit commencer par `OpenSSL 3.` (ou un numéro plus grand). Sinon, n'allez pas plus
   loin sur cette machine : l'`openssl` de macOS (LibreSSL) et OpenSSL 1.1 ne conviennent pas, et
   les commandes de cette page (`shred`, `base64`, `tail -c`) sont celles de Linux.

   Créez la clé dans un dossier en mémoire, qui ne touche pas le disque :

   ```sh
   umask 077
   mkdir /dev/shm/cle-publication && cd /dev/shm/cle-publication
   openssl genpkey -algorithm ed25519 -out cle-publication-station.pem
   ```

   Le fichier `cle-publication-station.pem` est la **clé privée**. Elle ne doit être lisible que
   par vous (`ls -l` doit montrer `-rw-------`). Faites-en deux copies hors ligne (par exemple
   deux clés USB rangées à deux endroits). Ne la mettez ni dans le dépôt, ni dans un espace de
   stockage en ligne, ni dans un courriel. Ce dossier en mémoire disparaît à l'extinction de la
   machine : faites les copies et l'étape 4 dans la même séance.

   La **clé publique**, elle, peut être montrée à tout le monde. Pour l'afficher :

   ```sh
   printf 'ed25519:%s\n' "$(openssl pkey -in cle-publication-station.pem -pubout -outform DER | tail -c 32 | base64)"
   ```

   La réponse est une ligne de la forme `ed25519:` suivie de 44 caractères. Notez-la : c'est elle
   qui sert aux étapes suivantes. Depuis une copie du dépôt,
   `python3 -I tools/signature_publication.py cle-publique --cle-privee cle-publication-station.pem`
   donne la même ligne.

   **Relisez chacune des deux copies hors ligne**, avec la même commande, qui ne dépend pas des
   droits du fichier (une clé USB ne les garde pas toujours) :

   ```sh
   printf 'ed25519:%s\n' "$(openssl pkey -in /chemin/de/la/copie/cle-publication-station.pem -pubout -outform DER | tail -c 32 | base64)"
   ```

   Chaque copie doit rendre exactement la ligne notée plus haut. Une copie illisible découverte
   le jour où il faut redéposer le secret, c'est une clé perdue (paragraphe 8).

4. **Déposer la clé privée dans GitHub**, comme secret de l'environnement `publication` (et pas
   comme secret du dépôt : seule la tâche « brouillon », après l'accord du relecteur, doit la
   recevoir). **Ne déposez pas le secret tant que les étapes 1 et 2 ne sont pas faites et relues
   à l'écran** : sans relecteur obligatoire et sans restriction aux étiquettes `v*`, tout flux de
   toute branche peut recevoir la clé. Nom exact du secret : `CLE_PUBLICATION_STATION`. Valeur :
   tout le contenu du fichier `cle-publication-station.pem`, première ligne (« BEGIN ») et
   dernière ligne (« END ») comprises.

   La voie normale est l'outil `gh` : la clé va du fichier à GitHub sans passer par l'écran, par
   le presse-papiers ni par l'historique du terminal.

   ```sh
   gh secret set CLE_PUBLICATION_STATION --env publication --repo rtk-community/rtkc-station < cle-publication-station.pem
   ```

   Sans `gh` seulement, par la page de GitHub (Settings › Environments › `publication` › « Add
   environment secret ») : la clé passe alors par l'écran et par le presse-papiers, ce que
   l'étape 3 demande d'éviter. Prenez ces précautions : personne derrière l'écran, pas de partage
   d'écran ni d'enregistrement en cours ; historique et synchronisation du presse-papiers entre
   appareils coupés ; un éditeur sans sauvegarde automatique ni copie de récupération ; videz le
   presse-papiers aussitôt après. En cas de doute sur l'un de ces points, considérez la clé comme
   vue par quelqu'un d'autre et recommencez à l'étape 3.

   GitHub ne montre plus jamais la valeur d'un secret : gardez vos copies hors ligne. Une fois
   le secret déposé **et les deux copies relues**, effacez le fichier de l'ordinateur :

   ```sh
   shred -u cle-publication-station.pem
   ```

   Si vous avez créé la clé ailleurs que dans un dossier en mémoire, sachez que `shred` ne
   garantit rien sur un disque SSD ni sur une carte SD : le contenu peut rester lisible par
   quelqu'un qui aurait le disque en main. C'est une limite à accepter, ou une raison de refaire
   la clé dans `/dev/shm`.

5. **Déposer la clé publique dans le dépôt**, par une modification relue comme les autres
   (« pull request »). Elle va à cinq endroits, qui doivent porter la même ligne : le fichier
   `deploy/station/cle-publication.pub`, et la ligne `CLE_PUBLICATION="…"` de chacun des trois
   scripts qui vérifient un paquet. Reporter aussi la même clé dans la définition de secours
   de ST_PUBLICATION dans `c_port/station-majour/src/st_enligne.c` pour les compilations directes.
   La compilation habituelle lit la clé du fichier public. Depuis la racine d'une copie du dépôt :

   ```sh
   cle='ed25519:…'        # la ligne affichée à l'étape 3
   printf '%s\n' "$cle" > deploy/station/cle-publication.pub
   sed -i "s#^CLE_PUBLICATION=\".*\"\$#CLE_PUBLICATION=\"$cle\"#" \
     deploy/station/install.sh deploy/station/mettre-a-jour.sh c_port/station-paquet/mettre-a-jour.sh
   python3 -I tools/signature_publication.py depot
   python3 -I deploy/station/test-signature-paquet.py
   ```

   L'avant-dernière commande doit répondre « clé de publication : ed25519:…, la même dans 3
   scripts ». Le relecteur compare la clé de la modification avec celle que le responsable lui
   donne par un autre canal (de vive voix, par exemple) : c'est cette relecture qui garantit
   que la clé du dépôt est bien la sienne.

   **Dans la même modification**, mettez à jour les textes qui citent la clé. Sans cela, la
   page que citent les notes d'une version dirait le contraire de ce que le lecteur vient de
   télécharger. Pour la première clé, c'est fait depuis le 23 décembre 2026 : les phrases qui
   disaient que la clé n'existait pas encore ont été retirées. Pour un remplacement
   (paragraphe 8) :
   - cette page, paragraphe 8 : la nouvelle clé `ed25519:…` et sa date de mise en service, sur
     la première ligne, et une ligne pour l'ancienne ;
   - `CHANGELOG.md`, rubrique « À venir » : une ligne qui dit le changement de clé et sa date.

   Puis contrôlez :

   ```sh
   python3 -I tools/signature_publication.py depot --exiger
   ```

   Cette commande, que le flux lance avant de créer une version, refuse tant que cette page ne
   cite pas la clé du dépôt. Elle ne lit pas les trois autres textes : c'est au relecteur de les
   vérifier.

Pourquoi la clé est écrite dans les scripts : un paquet, son `SHA256SUMS` et sa signature sont
téléchargés au même endroit. Si la clé publique venait aussi de là, celui qui remplacerait le
paquet remplacerait la clé avec. Elle vient donc du dépôt, avec le script d'installation.

## 3. Numéros de version

- Le numéro de la Station est dans un seul fichier : `c_port/station/VERSION`, de la forme
  `MAJEUR.MINEUR.CORRECTIF` (par exemple `1.0.0`), sans suffixe. C'est ce que répond
  `rtkc-station --version` pour une version définitive.
- Une **version définitive** porte l'étiquette `vX.Y.Z` (par exemple `v1.0.0`).
- Une **version candidate** porte l'étiquette `vX.Y.Z-rc.N` (par exemple `v1.0.0-rc.1`, puis
  `v1.0.0-rc.2`) : N est un nombre entier à partir de 1, précédé d'un point. `X.Y.Z` doit être
  le numéro du fichier `VERSION`.
- Pour une version candidate, **le fichier `VERSION` ne change pas**, mais **le programme annonce
  la version candidate** : le paquet `1.0.0-rc.1` contient un programme qui répond `1.0.0-rc.1` à
  `--version`, dans la page, dans ses rapports et dans ses annonces au hub. Le fichier
  `CONSTRUCTION` du paquet le redit : `version : 1.0.0-rc.1 (paquet 1.0.0-rc.1)`, avec le commit.
- **Ordre des versions pour les mises à jour signées** (par un hub ou par l'envoi d'une archive
  signée) : `1.0.0-rc.1`, puis `1.0.0-rc.2`, … `1.0.0-rc.9`, `1.0.0-rc.10`, puis `1.0.0`. Une Station ne recule
  jamais et ne réinstalle pas la version qu'elle a déjà. Cet ordre est celui de la norme SemVer,
  que le programme applique.
- **Le point avant N compte.** SemVer compare comme un nombre un identifiant fait seulement de
  chiffres (`rc.10` vient après `rc.9`), mais comme un texte `rc10`, qu'il classerait avant `rc2`.
  Le flux, `construire.sh` et `make` refusent donc la forme collée (`1.0.0-rc1`), ainsi que
  `rc.0` et un zéro devant (`rc.01`). C'est aussi la forme que la page de la Station montre déjà
  pour une version d'essai. Les deux formes ne se mélangent pas : une fois une étiquette posée
  sous une forme, on la garde.
- Un programme construit sur place (`make`, `--from-source`) annonce le numéro de `VERSION`, sans
  suffixe, même si aucune version définitive de ce numéro n'existe encore : une mise à jour signée
  vers une candidate ou vers la version définitive du même numéro lui sera refusée.
- Pour passer à un autre numéro (par exemple `1.0.1`), on change `c_port/station/VERSION` par une
  modification relue comme les autres. `make test` vérifie que le programme annonce bien ce
  numéro.

Ces règles sont contrôlées par `tools/version_publication.py` (lancé par le flux), par
`construire.sh`, qui refuse une version `X.Y.Z` ou `X.Y.Z-rc.N` d'un autre numéro que `VERSION`,
et par `make test`, qui construit aussi un programme candidat, vérifie ce qu'il annonce, et joue
l'ordre des mises à jour signées avec une clé créée pour l'essai.
Pour essayer une étiquette avant de la poser :

```sh
python3 -I tools/version_publication.py refs/tags/v1.0.0-rc.2
```

## 4. Publier, pas à pas

1. **Préparer, par une modification relue et entrée dans `main` :**
   - le fichier `docs/notes-de-version/<version>.json` avec `severity` (`normal`, `security` ou `serious`) et
     les tableaux `fr` et `en` de une à trois lignes non vides chacun.
   - les notes `docs/notes-de-version/<version>.md` (par exemple `1.0.0-rc.2.md`) ;
   - une ligne dans `CHANGELOG.md` qui cite la version (sans elle, le flux refuse l'étiquette) ;
   - le paragraphe « État du projet » du `README.md` : dire qu'une version candidate existe,
     qu'elle s'installe depuis le paquet téléchargé (`--binary`) ou en ligne en donnant son
     numéro (`--version X.Y.Z-rc.N`), et que l'installation en ligne sans numéro ne propose que
     les versions définitives ;
   - si la version apporte un nouvel outil du pare-feu, dans ses notes : « Le bouton de la page ne met
     pas à jour l'outil du pare-feu. Si votre Station a un pare-feu, lancez une fois `install.sh` ou
     `mettre-a-jour.sh`. » ;
   - `c_port/station/VERSION`, seulement si le numéro change.
2. **Vérifier que les essais sont verts** sur le commit de `main` qu'on va étiqueter (flux
   « Station » dans l'onglet « Actions »). Le flux de publication ne rejoue pas ces essais.
3. **Faire un essai à blanc** : onglet « Actions » › « Publication » › « Run workflow », sur la
   branche `main`. Les trois paquets sont construits et contrôlés, rien n'est créé. Si une tâche
   échoue, corriger avant d'aller plus loin. Le faire juste avant l'étiquette : Alpine peut avoir
   changé la version d'une bibliothèque liée. La construction s'arrête alors sur une ligne
   « licences : … texte de la version …, paquet Alpine … en version … ». Dans ce cas :
   - prendre le fichier de licence de la nouvelle version dans les sources officielles (colonne
     « origine » de `c_port/station-paquet/licences/versions.tsv`) et le comparer au texte gardé.
     musl a deux lignes : `COPYRIGHT`, et l'en-tête de `src/string/arm/memcpy.S` ;
   - s'il a changé, remplacer le texte ; dans tous les cas, mettre à jour la version, l'empreinte
     et l'origine dans `versions.tsv`, et la version dans `THIRD_PARTY.md` § 1 ;
   - lancer `python3 -I tools/licences_paquet.py depot`, puis faire entrer la modification dans
     `main` et refaire l'essai à blanc.
4. **Poser l'étiquette** sur ce commit et la pousser :

   ```sh
   git switch main && git pull
   git tag v1.0.0-rc.2
   git push origin v1.0.0-rc.2
   ```

5. **Suivre le flux** dans l'onglet « Actions ». Quand les trois paquets sont construits, GitHub
   demande l'accord du relecteur (« Review deployments ») : c'est cet accord qui donne la clé
   privée à la tâche « brouillon ». **Si aucun accord n'est demandé, l'environnement n'est pas
   protégé** : annulez l'exécution et refaites les étapes 1 et 2 du paragraphe 2 avant toute
   autre étiquette. Avant de donner l'accord, le relecteur contrôle, sur la page de l'exécution :
   - que c'est bien le flux « Publication » (fichier `.github/workflows/publication.yml`), et
     pas un autre flux qui demanderait le même environnement ;
   - que la référence est l'étiquette attendue (`v1.0.0-rc.2`, par exemple), posée par une
     personne connue ;
   - que la tâche « version et étiquette » est verte, étapes « Le commit de l'étiquette est
     dans main » et « Règles de l'environnement » comprises ;
   - que le commit affiché est celui de `main` qui a été relu et essayé (étape 2), et que les
     trois tâches « paquet » sont vertes.

   Un seul doute : refuser (« Reject »). Rien n'est alors signé ni créé.
6. **Relire le brouillon** dans « Releases » : trois archives, trois manifestes signés (*.manifest.json), un fichier `SHA256SUMS`,
   un fichier `SHA256SUMS.sig`, les notes (elles rappellent la clé publique : comparez-la au
   fichier `deploy/station/cle-publication.pub` du dépôt), la case « pre-release »
   cochée pour une version candidate. Télécharger au moins un paquet et le vérifier comme au
   paragraphe 5. L'essayer sur une machine si possible. Si un
   paquet a été essayé sur une machine, corriger dans le brouillon la phrase des notes qui dit
   que les paquets n'ont été installés nulle part : dire sur quelle machine et ce qui a été vu.
7. **Publier** : bouton « Publish release ». C'est le seul geste qui rend la version publique.
8. **Mettre à jour les commandes d'installation**, juste après la publication et pas avant : dans
   `README.md`, `README.en.md`, `INSTALL.md`, `docs/station/INSTALLATION.md` et
   `docs/guides/installer-station.md`, remplacer le numéro partout, d'abord aux deux endroits : l'adresse du script
   (`.../raw/vX.Y.Z/deploy/station/install.sh`) et `--version X.Y.Z`. Chaque version s'installe avec
   le script de son étiquette ; `deploy/station/test-install-version.py` vérifie que les deux
   numéros sont les mêmes.

En cas d'échec d'une tâche : la relancer (« Re-run jobs »), ou lancer le flux à la main sur
l'étiquette. Si un brouillon existe déjà pour cette étiquette, le flux refuse de l'écraser : le
supprimer d'abord (paragraphe 6).

### Surveiller les versions entre deux publications

Le flux **Versions des bibliothèques de la Station** compare chaque mardi à
5 h 37 UTC les versions de `c_port/station-paquet/licences/versions.tsv` aux
index Alpine des trois architectures. Il reprend l’image épinglée et le dépôt
de la construction. On peut le déclencher à la main dans Actions ou lancer
`python3 -I tools/veille_paquet.py` sur un poste avec Docker. Sur une demande
de fusion, seuls les essais avec des index fabriqués sont lancés.

Si le flux échoue, lire le nom de la bibliothèque et l’architecture. Vérifier
la version disponible et suivre la procédure de mise à jour des licences du
§ 4, puis refaire la construction à blanc. Un index qui ne répond pas est
redemandé trois fois, puis annoncé « index indisponible », à part des écarts de
version : rétablir son accès et relancer la veille. Le flux ne publie aucun paquet.

La comparaison porte sur les versions amont figurant dans le tableau.
Elle ne détecte pas une révision Alpine seule (`-rN`) et ne remplace pas
la lecture des avis des mainteneurs. Les programmes déjà installés conservent
les bibliothèques liées lors de leur construction. Pour une correction grave
applicable à la Station, l’objectif proposé est de mettre à disposition un
paquet signé sous 48 heures après la disponibilité des paquets corrigés,
une fois les vérifications de publication réussies.

## 5. Vérifier un paquet téléchargé

Chaque version porte trois sortes de fichiers : les paquets, `SHA256SUMS` (l'empreinte de chaque
paquet) et `SHA256SUMS.sig` (la signature de `SHA256SUMS` par la clé de publication). Vérifier un
paquet, c'est vérifier la signature de `SHA256SUMS`, puis l'empreinte du paquet.

Téléchargez depuis la page de la version, dans le même dossier : le paquet de votre machine,
`SHA256SUMS` et `SHA256SUMS.sig`.

| Machine | Paquet |
| --- | --- |
| Raspberry Pi 3, 4, 5, Zero 2 W et autres ARM, système 64 bits (`uname -m` répond `aarch64`) | `rtkc-station-c-<version>-aarch64-unknown-linux-musl.tar.gz` |
| Raspberry Pi 2, 3, 4, 5, Zero 2 W et autres ARMv7, système 32 bits (`uname -m` répond `armv7l`) | `rtkc-station-c-<version>-armv7-unknown-linux-musleabihf.tar.gz` |
| PC 64 bits (`x86_64`) | `rtkc-station-c-<version>-x86_64-unknown-linux-musl.tar.gz` |
| Raspberry Pi 1, Zero et Zero W (`uname -m` répond `armv6l`) | aucun paquet : le paquet `armv7` n'y démarre pas. Construction depuis les sources (`--from-source`), jamais essayée sur ces modèles |

**Avec le script d'installation.** Prenez `install.sh` dans le dépôt (pas dans le paquet que vous
voulez vérifier), puis, dans le dossier des trois fichiers :

```sh
curl -fsSLO https://github.com/rtk-community/rtkc-station/raw/main/deploy/station/install.sh
bash install.sh --verifier rtkc-station-c-<version>-<cible>.tar.gz
```

Rien n'est installé, et `sudo` n'est pas nécessaire. La réponse attendue est une ligne
« signature de publication vérifiée (clé ed25519:…), empreinte de … vérifiée ». Toute autre
réponse (« signature absente », « signature fausse », « empreinte SHA-256 fausse »…) veut dire :
n'installez pas ce fichier.

**À la main, avec `openssl` seulement** (OpenSSL 3). La clé publique est la ligne du fichier
[`deploy/station/cle-publication.pub`](../deploy/station) du dépôt, branche `main` ; la même est
écrite au paragraphe 8 de cette page. **Ne la prenez jamais sur la page de la version** : ses
notes la rappellent, mais cette page se modifie avec les mêmes droits que les fichiers à
télécharger. Qui remplacerait le paquet y remplacerait aussi la clé.

```sh
cle='ed25519:…'        # la ligne de deploy/station/cle-publication.pub
{ printf '\060\052\060\005\006\003\053\145\160\003\041\000'; printf '%s' "${cle#ed25519:}" | base64 -d; } > cle-publication.der
sed 's/^ed25519://' SHA256SUMS.sig | base64 -d > SHA256SUMS.sig.bin
openssl pkeyutl -verify -pubin -inkey cle-publication.der -keyform DER -rawin -in SHA256SUMS -sigfile SHA256SUMS.sig.bin \
  && sha256sum -c --ignore-missing SHA256SUMS
```

La première réponse doit être `Signature Verified Successfully`, la seconde `OK` pour votre
paquet. (La deuxième ligne remet la clé au format qu'attend `openssl` : un en-tête fixe de 12
octets, puis les 32 octets de la clé.)

**Ce que cette vérification prouve, et ce qu'elle ne prouve pas.** Elle prouve que le paquet est
celui que le flux de publication du dépôt a signé : quelqu'un qui remplacerait les fichiers de la
page de téléchargement, sans la clé privée, serait refusé. Elle ne prouve rien si le dépôt
lui-même, ou la clé privée, est tombé entre d'autres mains : la clé publique et le script
viennent du dépôt. Comparez la clé affichée par le script avec celle du paragraphe 8 de cette
page, lue dans le dépôt, et avec l'historique du fichier de la clé
(`git log -p -- deploy/station/cle-publication.pub`, ou « History » sur sa page) : elle ne change
que par une modification relue et annoncée (paragraphe 8). La clé rappelée dans les notes d'une
version ne sert pas de référence.

Deux refus de plus protègent d'un paquet authentique mais ancien, que quelqu'un remettrait à la
place du bon (il porte une vraie signature) :

- **version minimale** : les trois scripts portent une ligne `VERSION_MINIMALE="…"`, vide
  aujourd'hui. Quand elle est remplie (paragraphe 8), tout paquet publié plus ancien est refusé,
  même bien signé ;
- **pas de retour en arrière sans le dire** : sans `--version`, `install.sh` ne remplace pas un
  programme installé par une version plus ancienne, et `mettre-a-jour.sh` refuse un paquet publié
  plus ancien que la version en service. Le retour voulu se demande : `install.sh --version
  X.Y.Z`, ou `mettre-a-jour.sh --version-anterieure`. La version minimale reste appliquée.

Pour installer depuis le paquet vérifié :

```sh
tar xzf rtkc-station-c-<version>-<cible>.tar.gz
cd rtkc-station-c-<version>-<cible>
cat CONSTRUCTION                      # version, commit, empreintes des programmes
ls licences                           # licences des autres projets (absent de 1.0.0-rc.1)
less install.sh                       # le lire avant de le lancer
sudo bash install.sh --binary ./rtkc-station
```

Avec `--binary`, le script ne vérifie plus rien : il installe le programme que vous lui donnez.
C'est la seule dérogation, faite pour un programme construit sur place ou sorti d'un paquet que
vous venez de vérifier.

Aucun accès à Internet n'est nécessaire si `nftables` et `python3` sont déjà sur la machine : l'outil
du pare-feu (`rtkc-pare-feu`) est dans le paquet.
Gardez-le à côté de `install.sh`, qui vérifie son empreinte SHA-256 avant de le lancer. Les paquets
1.0.0-rc.1 et 1.0.0-rc.2 ne le contiennent pas : l'`install.sh` qu'ils contiennent le télécharge.

Sur une Station déjà en service, utilisez `bash mettre-a-jour.sh` à la place de la dernière ligne :
il contrôle la configuration avant tout changement et prépare le retour arrière. Laissez
`SHA256SUMS`, `SHA256SUMS.sig` et l'archive `.tar.gz` à côté du dossier décompressé : sans ces
trois fichiers, le script s'arrête sans rien changer. Il vérifie la signature et l'empreinte de
l'archive, la décompresse dans un dossier à lui, et **installe les fichiers de cette archive
vérifiée**, pas ceux du dossier que vous avez décompressé. Si un fichier du dossier diffère de
l'archive, il s'arrête et le nomme : décompressez de nouveau. Ce contrôle rattrape une erreur de
fichier ; il ne remplace pas la vérification ci-dessus, faite avant de décompresser, parce que
`mettre-a-jour.sh` vient du paquet lui-même.
Pour un paquet que vous avez construit vous-même (`construire.sh`), qui n'a pas de signature :
`bash mettre-a-jour.sh --paquet-non-publie`.
Si la base ne diffusait déjà pas avant la mise à jour (récepteur débranché ou muet), le script le dit
et la mise à jour peut réussir. Si, avec la nouvelle version, le récepteur n'est plus vu ou n'envoie plus
rien, ou si un caster refuse la base, il annonce un échec et donne la commande de retour. Si une sortie
n'est pas encore reliée au bout d'une minute, la mise à jour est faite et le script le signale.

**Station installée à côté d'une ancienne installation.** Avant de changer de nom, la Station
rangeait ses fichiers ailleurs : `/etc/millipede-station`, `/var/lib/millipede-station` et le
service `/etc/systemd/system/millipede-station.service`. Si la Station actuelle a été installée à
côté (`install.sh --sans-reprise`), sans reprendre l'ancienne, ces fichiers sont toujours là.
`install.sh`, que `mettre-a-jour.sh` appelle, les voit et veut alors « reprendre » l'ancienne
Station ; comme la Station actuelle existe déjà, il refuse. Dans ce cas, ajoutez `--sans-reprise`
à la commande que vous lancez d'habitude, sans retirer ses autres options :

```sh
bash mettre-a-jour.sh --sans-reprise
# ou, si vous mettez à jour sans toucher au pare-feu de la machine :
bash mettre-a-jour.sh --sans-pare-feu --sans-reprise
```

- **Ce que fait l'option.** Elle est transmise à `install.sh` : l'ancienne installation est
  laissée telle quelle, ni reprise, ni arrêtée, ni renommée, ni effacée. Le reste de la mise à
  jour est le même (contrôle de la configuration, copie de sauvegarde, retour arrière).
- **Le pare-feu est un choix à part.** `--sans-reprise` n'y change rien. Sans `--sans-pare-feu`,
  `install.sh` lance l'installation du pare-feu de la machine à la fin de la mise à jour, comme
  pour toute Station ; s'il est déjà en service, ses règles sont renouvelées sans question. Si la
  machine a déjà un pare-feu que vous voulez garder tel quel (par exemple celui posé du temps de
  l'ancienne installation), ou si vous avez installé ou mis à jour avec `--sans-pare-feu`, gardez
  cette option.
- **Sans l'option**, `mettre-a-jour.sh` s'arrête avant sa première étape, dès qu'il trouve l'un
  de ces trois anciens fichiers ou dossiers : rien n'a changé, aucune copie n'est créée, et le
  message nomme l'option. Il ne l'ajoute jamais de lui-même : c'est à vous de l'écrire. L'arrêt
  vient aussi, avec le code 1, quand le script ne ferait qu'un contrôle (ancien paquet en service,
  script lancé sans `--vers-programme-unique`) : avec `--sans-reprise`, ce contrôle se fait comme
  d'habitude.
- **Condition.** L'ancienne Station doit être arrêtée et désactivée : dans le cas normal,
  `systemctl is-active millipede-station` répond `inactive` et
  `systemctl is-enabled millipede-station` répond `disabled`. Si l'une répond `active` ou
  `enabled`, `install.sh` refuse (deux programmes liraient les mêmes récepteurs). Il refuse aussi
  si un service de la Station actuelle est un lien vers l'ancienne. Ces deux refus arrivent à
  l'étape 6, après la copie de sauvegarde : le programme, le lanceur et le service n'ont pas
  changé, et le retour arrière que le message propose n'est en général pas utile. Une exception :
  une ancienne Station Master qui passe pour la première fois au programme unique. L'étape 5 a
  alors déjà écrit sa provenance « master » ; lancez le retour arrière, qui la retire (il
  redémarre le service).
- **Ne renommez pas et n'effacez pas les anciens dossiers** pour faire passer la mise à jour :
  ils servent au retour vers l'ancienne Station, et d'autres services de la machine peuvent
  encore les lire.
- Si l'ancienne Station est celle qui est en service (elle n'a jamais été reprise ni remplacée),
  ce n'est pas ce cas : `install.sh` la reprend, sans `--sans-reprise`.

Essayé sur PC, avec un faux `install.sh` et un faux systemd : `deploy/station/test-reprise-ancienne.py`,
lancé à chaque modification par les contrôles automatiques du dépôt, et le cas 8 de
`c_port/station-paquet/banc/unique.sh`, lancé à la main seulement. Pas essayé sur un Raspberry Pi,
ni avec le vrai `install.sh` lancé en entier.

L'autre script de mise à jour du dépôt, `deploy/station/mettre-a-jour.sh`, fait de même : même
option, même arrêt avant sa première étape, même message. Il n'est dans aucun paquet publié (les
paquets publiés portent celui de `c_port/station-paquet`) ; il sert à un paquet assemblé à la main
avec les fichiers de `deploy/station`. Deux différences. Quand l'ancienne Station n'a jamais été
reprise (le service `rtkc-station.service` est absent de `/etc/systemd/system`, ou n'est qu'un lien
vers l'ancien), il renvoie comme avant vers `install.sh`, avec ou sans l'option. Et, avec
l'option, il pose lui-même les deux questions d'`install.sh` avant sa première étape : si
l'ancienne Station est encore active ou activée, ou si un service de cette Station est un lien
vers l'ancienne, il s'arrête là, sans copie de sauvegarde ni retour arrière proposé. Le script
des paquets ne le fait pas encore : dans ce cas, son refus vient d'`install.sh`, après la copie
de sauvegarde, et rien n'est changé sur la machine. Essayé sur PC par le même essai, de la même
façon ; pas sur un Raspberry Pi.

**Installation en ligne.** Le script télécharge sous le nom d'étiquette du flux, `vX.Y.Z` :
`sudo bash install.sh` prend la dernière version définitive publiée,
`sudo bash install.sh --version X.Y.Z` une version précise, candidate comprise, avec l'`install.sh` de
son étiquette. Il vérifie la
signature avant d'installer. Limites : paragraphe 7.

## 6. Retour arrière

**Un brouillon raté** (mauvais fichiers, mauvaises notes) : le supprimer dans « Releases ».
Personne ne l'a vu. Corriger, puis relancer le flux à la main sur la même étiquette. Si la
correction demande un autre commit, ne pas déplacer l'étiquette : poser la suivante (`-rc.2`).
Une étiquette déplacée arrête le flux : avant de créer le brouillon, il compare le commit de
l'étiquette à celui des paquets, et ne crée rien s'ils diffèrent.

**Une version publiée qui se révèle fautive :**

1. la retirer de la vue du public en la repassant en brouillon
   (`gh release edit v1.0.0-rc.1 --draft`), ou au moins la marquer « pre-release » pour qu'elle ne
   soit plus la dernière version proposée ;
2. écrire en tête de ses notes ce qui ne va pas ;
3. corriger dans `main`, puis publier une nouvelle version avec un nouveau numéro. On ne remplace
   jamais les fichiers d'une version déjà publiée, et on ne réutilise jamais une étiquette : des
   personnes ont peut-être déjà vérifié les anciennes empreintes.

**Sur une Station déjà mise à jour avec le paquet fautif :** `mettre-a-jour.sh` a gardé le
programme, le lanceur et le service d'avant, et a affiché la commande de retour. Elle a cette
forme :

```sh
sudo bash <dossier de la copie>/retour-arriere.sh
```

Ajoutez `--config` pour remettre aussi le fichier `station.toml` d'avant la mise à jour.

Les réglages de la page restent dans les deux cas, et la 1.0.0-rc.2 les relit. Ceux qu'elle ne connaît pas
attendent la mise à jour suivante dans `vigie-ajouts.json`. Le détail est dans
[Une seule Station](exploitation/station-unique.md), paragraphe 5. Avant de publier, l'essai se joue avec le
programme du paquet publié :

```sh
make -C c_port essai-retour-version ANCIEN=<dossier du paquet 1.0.0-rc.2>/rtkc-station
```

Un réglage ajouté à la page après la 1.0.0-rc.2 va dans `vigie-ajouts.json`, jamais dans `vigie.json` : la
1.0.0-rc.2 refuse le fichier entier pour une seule clé inconnue. La liste des clés est au début de la
lecture des réglages, dans `c_port/station-reseau/src/st_vigie.c`.

**Après une mise à jour faite depuis la page (ou par le hub) :** la nouvelle version n'est gardée que
si la base diffuse comme avant. Sinon la Station relance d'abord la nouvelle version, puis revient
seule à l'ancienne, un quart d'heure environ après la mise à jour. Une Station sans récepteur, à régler
ou déjà muette se met à jour aussi, depuis la page comme par le hub. Pour choisir vous-même la
version :

```sh
sudo bash install.sh --version 1.0.0-rc.2
```

Le script met en service la version demandée, même si la page en avait posé une autre, et annonce un
échec si elle ne tourne pas.

## 7. Limites connues

- **La première version candidate, 1.0.0-rc.1, est la première à passer par ce flux.** La clé
  de publication est en service depuis le 23 décembre 2026 (paragraphe 8). Avant cette version,
  le flux n'avait tourné dans GitHub qu'en essai à blanc (paquets construits et contrôlés, rien
  de créé), et la signature et sa vérification n'avaient été essayées qu'avec des clés jetables.
- **Il faut OpenSSL 3 sur la machine** pour vérifier une signature : c'est la version de
  Raspberry Pi OS 12 « Bookworm », de Debian 12 et d'Ubuntu 24.04. La vérification a été essayée
  avec OpenSSL 3.0.13 (Ubuntu 24.04) seulement, pas sur un Raspberry Pi. Sur un système plus
  ancien (OpenSSL 1.1), le script s'arrête et le dit : vérifiez alors le paquet sur un autre
  ordinateur, puis installez avec `--binary`.
- **La signature ne couvre que les paquets publiés.** `--from-source` construit le code de la
  branche `main` pris par `git`, et `--binary` installe ce qu'on lui donne : ni l'un ni l'autre
  ne vérifie de signature. Avec `--binary` ou `--from-source`, si aucun lanceur n'est à côté du
  script ni déjà installé, `install.sh` le télécharge depuis la branche `main`, sans contrôle.
- **Paquets 1.0.0-rc.1 : `mettre-a-jour.sh` ne connaît pas `--sans-reprise`.** Sur une Station
  installée à côté d'une ancienne installation (paragraphe 5), le `mettre-a-jour.sh` de ces
  paquets échoue à l'étape 6 (« installation en échec »), après avoir créé sa copie de sauvegarde.
  Le programme, le lanceur, le service et la configuration n'ont pas changé. Ne lancez pas le
  retour arrière que le message propose : il n'y a rien à défaire, et il redémarrerait le service
  pour rien. Une exception : une ancienne Station Master qui passait pour la première fois au
  programme unique ; l'étape 5 a écrit sa provenance « master », et le retour arrière la retire.
  L'option existe à partir de la 1.0.0-rc.2 : c'est le `mettre-a-jour.sh` du paquet 1.0.0-rc.2
  qu'il faut lancer, avec `--sans-reprise`.
- **`mettre-a-jour.sh` vient du paquet qu'il vérifie.** Son contrôle rattrape une erreur de
  fichier, pas un paquet fabriqué par quelqu'un d'autre : la vraie vérification est celle du
  paragraphe 5, avant de décompresser.
- **Un paquet ancien et bien signé reste accepté tant que la version minimale est vide.** La
  signature ne dit pas qu'une version est la dernière. Le refus de reculer (paragraphe 5) ne
  joue que si un programme est déjà installé et répond à `--version` ; sur une machine neuve, ou
  avec `--version`, seul le relèvement de `VERSION_MINIMALE` (paragraphe 8) écarte une version
  retirée. Et une copie ancienne d'`install.sh` garde son ancienne version minimale : reprenez
  toujours le script dans le dépôt.
- **Contrôle des règles de l'environnement : joué une seule fois dans GitHub**, pour l'étiquette
  `v1.0.0-rc.1`, où il a passé (avant de construire, puis avant de signer). Avant cela,
  `tools/environnement_publication.py` n'avait été essayé que sur des réponses écrites pour
  l'essai, d'après la forme documentée de l'API de GitHub. Si le jeton du flux n'a pas le droit de
  lire ces règles, ou si la forme des réponses change, le flux s'arrête avant de construire, sans
  rien signer : cela se voit à l'étiquette, pas à l'essai à blanc (qui ne fait pas ce contrôle).
- **Passage des paquets entre les tâches : joué une seule fois dans GitHub**, pour l'étiquette
  `v1.0.0-rc.1`. Les versions des actions `upload-artifact` et `download-artifact` sont fixées
  par leur empreinte, relevée dans leurs dépôts. Un essai à blanc ne dépose rien : ce passage ne
  se voit qu'à l'étiquette.
- **Raspberry Pi 1, Zero et Zero W (`armv6l`) : aucun paquet.** Voir le tableau du paragraphe 5.
- **Installation en ligne : jamais essayée contre GitHub.** `deploy/station/install.sh` et le
  flux utilisent la même forme d'étiquette, `vX.Y.Z` (l'ancienne forme `station-vX.Y.Z` n'existe
  plus : aucune version n'a été publiée sous ce nom). C'est vérifié par un essai sur PC où le
  téléchargement est simulé : les fonctions de téléchargement du script sont remplacées par la
  lecture d'un dossier local, pour une version définitive et pour une candidate `X.Y.Z-rc.N`.
  Aucune requête HTTP n'est faite, aucune redirection réelle n'est suivie, et l'architecture de
  la machine n'est pas détectée par l'essai ; le téléchargement réel peut être essayé depuis que
  la version 1.0.0-rc.1 est publiée ; aucun essai de ce genre n'est consigné dans ce dépôt. L'`install.sh` de la
  1.0.0-rc.1 échouait toujours avec `--version` (il cherchait la version du système) ; celui de `main` est
  corrigé depuis la 1.0.0-rc.2. Trois limites : sans `--version`, le script suit la « dernière version » de GitHub,
  qui n'est jamais une version candidate ni un brouillon (il n'y a pas encore de version
  définitive : il ne trouve donc rien) ; une candidate se demande par
  `--version X.Y.Z-rc.N` ; et un script qui ne porterait pas la clé de publication refuserait
  toute installation en ligne (paragraphe 2).
- **Mise à jour signée d'une candidate : essayée sur PC seulement.** Le programme d'une version
  candidate annonce `X.Y.Z-rc.N`, et l'ordre des versions (paragraphe 3) est joué par les essais
  du programme, avec une clé créée pour l'essai. Le passage réel d'une candidate à la suivante ou
  à la version définitive, par un vrai hub ou par l'envoi d'une archive signée dans la page, n'a
  été fait sur aucune Station. Le passage depuis le paquet téléchargé, avec
  `bash mettre-a-jour.sh` (paragraphe 5), reste possible dans tous les cas.
- **Paquets non reproductibles au bit près.** Le fichier `CONSTRUCTION` contient la date ;
  l'archive garde les dates des fichiers ; l'image Alpine est figée par son empreinte, mais pas
  les versions des paquets Alpine pris dedans (elles sont notées après coup dans `CONSTRUCTION`) ;
  le compilateur est le clang 18 de la machine de construction. Deux constructions du même commit
  donnent donc deux empreintes différentes.
- **Licences des bibliothèques liées : absentes des paquets 1.0.0-rc.1.** Ils ne contiennent que
  la licence de la Station. À partir de la 1.0.0-rc.2, les paquets portent ces textes dans `licences/`, et le flux
  refuse un paquet où il en manque un. Ce contrôle est essayé sur PC avec de faux outils de
  construction ; il n'a pas encore tourné dans GitHub sur un paquet vraiment construit.
- **Les essais ne sont pas rejoués par le flux.** Il contrôle que chaque programme est statique,
  de la bonne architecture, et qu'il démarre (sous émulation pour ARM). Les preuves complètes
  sont celles du flux « Station », à vérifier à la main à l'étape 2.
- **Pas d'attestation de provenance GitHub** pour l'instant.
- **Un essai à blanc ne laisse pas de fichier à télécharger** : il dit seulement si la
  construction et les contrôles passent.

## 8. Clé de publication : perte, vol, remplacement

Reprendre les cinq emplacements du paragraphe 2, étape 5. Les Stations munies
de l’ancienne clé refuseront la nouvelle signature. Après vérification de la
nouvelle clé par une source indépendante, passer par le terminal avec le
script mis à jour pour installer la première version portant cette clé.

Clé publique en service : `ed25519:TLGx94ZQeCJB8BQjmCJmFZVITLA/xBTSfpEp6g6Sc8U=`, depuis le 23 décembre 2026. Chaque
remplacement ajoutera une ligne ici, avec sa date.

Version minimale acceptée par les scripts : aucune pour l'instant (`VERSION_MINIMALE=""`).

**Relever la version minimale.** Quand une version publiée est retirée pour une faute grave
(faille de sécurité, paquet fautif), écrivez dans les trois scripts, par une modification relue,
le numéro de la première version saine : `VERSION_MINIMALE="X.Y.Z"` (ou `X.Y.Z-rc.N`), la même
ligne dans `deploy/station/install.sh`, `deploy/station/mettre-a-jour.sh` et
`c_port/station-paquet/mettre-a-jour.sh`. `python3 -I tools/signature_publication.py depot`
refuse trois valeurs différentes, une valeur mal formée, ou une valeur plus grande que la version
du dépôt. Notez-la sur la ligne ci-dessus et dans `CHANGELOG.md`. Dès lors, les scripts repris
dans le dépôt refusent tout paquet plus ancien, même bien signé. Ne la relevez jamais au-delà de
la dernière version publiée : plus rien ne s'installerait.

**Changer de clé** se fait toujours de la même façon : nouvelle clé (paragraphe 2, étape 3),
nouveau secret à la place de l'ancien (étape 4), nouvelle clé publique dans le dépôt et dans les
trois scripts par une modification relue (étape 5), une ligne dans cette page et dans
`CHANGELOG.md`, puis une nouvelle version signée avec la nouvelle clé. Les scripts ne portent
qu'une clé : dès que la modification est dans `main`, l'ancienne n'est plus acceptée par
`install.sh`.

**La clé privée est perdue** (plus aucune copie, mais personne d'autre ne l'a) :

1. plus aucune version ne peut être signée avec elle ; changer de clé comme ci-dessus ;
2. les versions déjà publiées restent bonnes, mais les nouveaux scripts ne les acceptent plus :
   l'écrire en tête de leurs notes, avec l'ancienne clé publique pour qui veut les vérifier à
   la main (paragraphe 5) ;
3. publier une nouvelle version, signée avec la nouvelle clé.

**La clé privée a pu être vue ou copiée par quelqu'un d'autre** (ordinateur perdu, clé affichée
dans une conversation ou un journal, compte GitHub compromis, doute sérieux) :

1. tout de suite : supprimer le secret `CLE_PUBLICATION_STATION` de l'environnement
   `publication` ;
2. repasser en brouillon les versions signées depuis la date du doute
   (`gh release edit vX.Y.Z --draft`), et contrôler que les fichiers des versions plus anciennes
   n'ont pas changé (leurs empreintes sont dans leurs notes) ;
3. changer de clé comme ci-dessus, sans attendre ;
4. l'annoncer : en tête des notes des versions concernées, dans `CHANGELOG.md`, et par le canal
   de [`SECURITY.md`](../SECURITY.md). Dire à partir de quelle date une signature de l'ancienne
   clé ne vaut plus rien, et demander de reprendre `install.sh` dans le dépôt ;
5. publier une nouvelle version signée avec la nouvelle clé.

Une copie ancienne d'`install.sh` gardée sur une machine continue d'accepter l'ancienne clé :
c'est pour cela qu'il faut l'annoncer, et toujours reprendre le script dans le dépôt.

## Outil du pare-feu

`deploy/pare-feu/rtkc-pare-feu` est une copie de l'outil du dépôt `rtkc-hub`. Il se corrige dans le
hub, puis la copie se refait ici, avec quatre changements ensemble :

1. le fichier : `git -C <hub> show <commit>:deploy/pare-feu/rtkc-pare-feu > deploy/pare-feu/rtkc-pare-feu` ;
2. son empreinte (`sha256sum`) dans `FW_SHA256`, en tête du bloc « outil du pare-feu » de
   `deploy/station/install.sh` ;
3. la même empreinte sur sa ligne de `EXPORT` ;
4. le commit du hub dans le commentaire « Outil du pare-feu » de `EXPORT`.

La tâche `socle` de la CI et `deploy/station/test-pare-feu-empreinte.py` refusent une copie qui ne
correspond pas. `construire.sh` met l'outil dans le paquet, donc sous la signature.

## Manifeste de mise à jour en ligne

À côté de la note Markdown, préparer le fichier `docs/notes-de-version/X.Y.Z.json` avec le même numéro, suffixe de candidate compris.

```json
{"severity":"normal","fr":["Résumé de la version."],"en":["Release summary."]}
```

Choisir explicitement `normal`, `security` pour une correction de sécurité ou `serious` pour un défaut grave. Le flux s’arrête si la gravité manque. Prévoir une à trois lignes par langue.

Dans la tâche protégée, chaque archive donne un fichier `rtkc-station-<arch>.manifest.json` de 6 000 octets au plus. Le champ `signature` porte sur le champ `manifest` en UTF-8 compact à clés triées. La signature couvre l’édition, l’architecture, la version, les notes, la gravité, la taille et l’empreinte SHA-256 du programme, ainsi que celles de son archive. Les trois manifestes rejoignent les cinq fichiers existants.

Le premier passage à une version disposant du bouton utilise la procédure habituelle. Le bouton remplace uniquement le programme. Une version modifiant le lanceur ou le service doit le préciser dans ses notes et demander le passage par `mettre-a-jour.sh`. Le réglage d’installation automatique reste réservé au hub.

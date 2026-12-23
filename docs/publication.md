<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Publier une version de la Station

Cette page dit comment on fabrique les paquets de la Station et comment on en fait une version
GitHub. Elle s'adresse au mainteneur du dépôt. Le paragraphe 5 s'adresse à toute personne qui
télécharge un paquet.

**À retenir : rien ne se publie tout seul.** Le flux automatique fabrique les paquets et prépare
une version **en brouillon**, que le public ne voit pas. Une personne la relit et la publie à la
main.

**État au moment où cette page est écrite :** le flux n'a encore jamais tourné dans GitHub. Sa
syntaxe et ses scripts ont été contrôlés, mais la construction réelle des paquets (docker, image
Alpine, compilation croisée) n'a pas été rejouée. Le premier lancement doit donc être un **essai à
blanc** (paragraphe 4, étape 3).

## 1. Ce que fait le flux, et qui fait quoi

Le flux est le fichier [`.github/workflows/publication.yml`](../.github/workflows/publication.yml).
Il démarre dans deux cas seulement : une étiquette Git `v…` est poussée, ou quelqu'un le lance à
la main dans l'onglet « Actions ». Il ne démarre jamais pour une « pull request ».

| Qui | Fait quoi |
| --- | --- |
| Le mainteneur | prépare les notes et le journal, vérifie que les essais sont verts, pose l'étiquette, relit le brouillon, clique sur « Publier » |
| Le flux, tâche « version » | refuse l'étiquette si elle ne correspond pas à `c_port/station/VERSION`, si les notes manquent, si `CHANGELOG.md` ne cite pas la version ou si le commit n'est pas dans `main` |
| Le flux, tâche « paquet » (trois fois) | construit le paquet `aarch64`, `armv7` et `x86_64` avec `c_port/station-paquet/construire.sh`, puis le relit : contenu, programme statique de la bonne architecture, qui démarre et annonce le bon numéro |
| Le flux, tâche « brouillon » | calcule `SHA256SUMS`, écrit les notes, crée la version GitHub **en brouillon** avec les trois paquets |
| Un relecteur (si l'environnement est protégé, paragraphe 2) | donne son accord avant que la tâche « brouillon » démarre |
| L'utilisateur | vérifie l'empreinte du paquet qu'il a téléchargé (paragraphe 5) |

Les tâches « version » et « paquet » n'ont que le droit de lire le dépôt. Seule la tâche
« brouillon » peut écrire, et elle n'exécute aucun code de construction.

## 2. Réglages à faire une fois dans GitHub

Ces réglages ne sont pas dans le dépôt : ils se font dans les paramètres du dépôt, par une
personne qui en a les droits. Le flux fonctionne sans eux, mais ils ajoutent une barrière.

1. **Environnement `publication`** (Settings › Environments). GitHub le crée vide au premier
   lancement s'il n'existe pas. À régler :
   - « Required reviewers » : la ou les personnes qui doivent donner leur accord ;
   - « Deployment branches and tags » : seulement les étiquettes `v*` ;
   - ne pas autoriser les administrateurs à passer outre.
2. **Protection des étiquettes `v*`** (Settings › Rules › Rulesets, cible « tags ») : création
   réservée aux mainteneurs, suppression et déplacement interdits.
3. Aucun secret n'est nécessaire aujourd'hui : les paquets ne sont pas signés (paragraphe 7).

## 3. Numéros de version

- Le numéro du programme est dans un seul fichier : `c_port/station/VERSION`, de la forme
  `MAJEUR.MINEUR.CORRECTIF` (par exemple `1.0.0`). C'est ce que répond `rtkc-station --version`.
- Une **version définitive** porte l'étiquette `vX.Y.Z` (par exemple `v1.0.0`).
- Une **version candidate** porte l'étiquette `vX.Y.Z-rcN` (par exemple `v1.0.0-rc1`, puis
  `v1.0.0-rc2`). `X.Y.Z` doit être le numéro du fichier `VERSION`.
- Pour une version candidate, **le fichier `VERSION` ne change pas**. Le nom du paquet et la
  version GitHub disent `1.0.0-rc1` ; le programme, lui, annonce `1.0.0`. Le fichier
  `CONSTRUCTION` du paquet lève le doute : il contient la ligne
  `version : 1.0.0 (paquet 1.0.0-rc1)` et le commit.
- Pour passer à un autre numéro (par exemple `1.0.1`), on change `c_port/station/VERSION` par une
  modification relue comme les autres. `make test` vérifie que le programme annonce bien ce
  numéro.

Ces règles sont contrôlées par `tools/version_publication.py` (lancé par le flux) et par
`construire.sh`, qui refuse une version `X.Y.Z` ou `X.Y.Z-rcN` d'un autre numéro que `VERSION`.
Pour essayer une étiquette avant de la poser :

```sh
python3 -I tools/version_publication.py refs/tags/v1.0.0-rc1
```

## 4. Publier, pas à pas

1. **Préparer, par une modification relue et entrée dans `main` :**
   - les notes `docs/notes-de-version/<version>.md` (par exemple `1.0.0-rc1.md`) ;
   - une ligne dans `CHANGELOG.md` qui cite la version (sans elle, le flux refuse l'étiquette) ;
   - le paragraphe « État du projet » du `README.md` : dire qu'une version candidate existe,
     qu'elle s'installe depuis le paquet téléchargé (`--binary`), et que l'installation en ligne
     ne la trouve pas encore ;
   - `c_port/station/VERSION`, seulement si le numéro change.
2. **Vérifier que les essais sont verts** sur le commit de `main` qu'on va étiqueter (flux
   « Station » dans l'onglet « Actions »). Le flux de publication ne rejoue pas ces essais.
3. **Faire un essai à blanc** : onglet « Actions » › « Publication » › « Run workflow », sur la
   branche `main`. Les trois paquets sont construits et contrôlés, rien n'est créé. Si une tâche
   échoue, corriger avant d'aller plus loin.
4. **Poser l'étiquette** sur ce commit et la pousser :

   ```sh
   git switch main && git pull
   git tag v1.0.0-rc1
   git push origin v1.0.0-rc1
   ```

5. **Suivre le flux** dans l'onglet « Actions ». Si l'environnement `publication` demande un
   accord, le donner quand les trois paquets sont construits.
6. **Relire le brouillon** dans « Releases » : trois fichiers `.tar.gz`, un fichier `SHA256SUMS`,
   les notes, la case « pre-release » cochée pour une version candidate. Télécharger au moins un
   paquet et le vérifier comme au paragraphe 5. L'essayer sur une machine si possible. Si un
   paquet a été essayé sur une machine, corriger dans le brouillon la phrase des notes qui dit
   que les paquets n'ont été installés nulle part : dire sur quelle machine et ce qui a été vu.
7. **Publier** : bouton « Publish release ». C'est le seul geste qui rend la version publique.

En cas d'échec d'une tâche : la relancer (« Re-run jobs »), ou lancer le flux à la main sur
l'étiquette. Si un brouillon existe déjà pour cette étiquette, le flux refuse de l'écraser : le
supprimer d'abord (paragraphe 6).

## 5. Vérifier un paquet téléchargé

Téléchargez le paquet de votre machine et le fichier `SHA256SUMS` depuis la page de la version,
dans le même dossier.

| Machine | Paquet |
| --- | --- |
| Raspberry Pi et autres ARM 64 bits | `rtkc-station-c-<version>-aarch64-unknown-linux-musl.tar.gz` |
| Raspberry Pi et autres ARM 32 bits | `rtkc-station-c-<version>-armv7-unknown-linux-musleabihf.tar.gz` |
| PC 64 bits | `rtkc-station-c-<version>-x86_64-unknown-linux-musl.tar.gz` |

Puis, dans ce dossier :

```sh
sha256sum -c --ignore-missing SHA256SUMS
```

La commande doit répondre `OK` pour votre paquet. Sinon, n'installez pas : le fichier est abîmé ou
n'est pas celui de la version.

Comparez aussi l'empreinte avec celle qui est écrite dans les notes de la version, sur la page
GitHub.

**Ce que cette vérification prouve, et ce qu'elle ne prouve pas.** Elle prouve que le fichier est
arrivé entier et qu'il est celui de la page. Elle ne prouve pas qui l'a fabriqué : `SHA256SUMS`
vient du même endroit que le paquet, et les paquets ne sont pas signés.

Pour installer depuis le paquet vérifié :

```sh
tar xzf rtkc-station-c-<version>-<cible>.tar.gz
cd rtkc-station-c-<version>-<cible>
cat CONSTRUCTION                      # version, commit, empreintes des programmes
less install.sh                       # le lire avant de le lancer
sudo bash install.sh --binary ./rtkc-station
```

Sauf avec `--sans-pare-feu`, `install.sh` télécharge aussi l'outil du pare-feu depuis le dépôt
`rtkc-hub` (révision et empreinte SHA-256 fixées dans le script) : il faut `curl` et un accès à
Internet. Sans Internet, ajoutez `--sans-pare-feu` et réglez le pare-feu vous-même.

Sur une Station déjà en service, utilisez `bash mettre-a-jour.sh` à la place de la dernière ligne :
il contrôle la configuration avant tout changement et prépare le retour arrière.

Le script d'installation en ligne (sans `--binary`) ne trouve pas encore ces versions : voir le
paragraphe 7.

## 6. Retour arrière

**Un brouillon raté** (mauvais fichiers, mauvaises notes) : le supprimer dans « Releases ».
Personne ne l'a vu. Corriger, puis relancer le flux à la main sur la même étiquette. Si la
correction demande un autre commit, ne pas déplacer l'étiquette : poser la suivante (`-rc2`).
Une étiquette déplacée arrête le flux : avant de créer le brouillon, il compare le commit de
l'étiquette à celui des paquets, et ne crée rien s'ils diffèrent.

**Une version publiée qui se révèle fautive :**

1. la retirer de la vue du public en la repassant en brouillon
   (`gh release edit v1.0.0-rc1 --draft`), ou au moins la marquer « pre-release » pour qu'elle ne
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

## 7. Limites connues

- **Pas de signature.** Le dépôt n'a ni clé publique de publication ni contrôle d'une signature à
  l'installation. Le flux ne signe donc pas, et le dit dans les notes de chaque version. Il faut
  d'abord décider : quelle clé (distincte de celle d'un hub), où la garder, et quel format le
  script d'installation saura vérifier. La clé privée irait dans un secret de l'environnement
  `publication`, jamais dans le dépôt. Le jour où une clé publique est versionnée à
  l'emplacement `deploy/station/cle-publication.pub`, le flux s'arrête tant que la signature n'y a
  pas été écrite : il ne produira pas de paquets non signés en silence.
- **Le script d'installation en ligne ne trouve pas ces versions.** `deploy/station/install.sh`
  cherche une étiquette de la forme `station-vX.Y.Z`, et ne lit que la dernière version
  définitive ; le flux crée des étiquettes `vX.Y.Z`. Tant que l'un des deux n'est pas aligné sur
  l'autre, une version s'installe depuis le paquet téléchargé (paragraphe 5) ou par
  `--from-source`.
- **Le programme d'une version candidate annonce le numéro définitif** (`1.0.0` pour
  `1.0.0-rc1`). Seuls le nom du paquet et le fichier `CONSTRUCTION` distinguent deux candidates.
  Conséquence : une Station installée depuis une version candidate ne peut pas être mise à jour
  par un hub, ni par l'envoi d'une archive signée, vers une autre candidate ou vers la version
  définitive du même numéro. Le programme annonce déjà ce numéro, et la mise à jour signée
  refuse une version « déjà installée ou antérieure ». Le passage se fait depuis le paquet
  téléchargé, avec `bash mettre-a-jour.sh` (paragraphe 5). Faire porter `X.Y.Z-rcN` au programme
  d'une candidate lèverait cette limite : c'est à décider à part.
- **Paquets non reproductibles au bit près.** Le fichier `CONSTRUCTION` contient la date ;
  l'archive garde les dates des fichiers ; l'image Alpine est figée par son empreinte, mais pas
  les versions des paquets Alpine pris dedans (elles sont notées après coup dans `CONSTRUCTION`) ;
  le compilateur est le clang 18 de la machine de construction. Deux constructions du même commit
  donnent donc deux empreintes différentes.
- **Les essais ne sont pas rejoués par le flux.** Il contrôle que chaque programme est statique,
  de la bonne architecture, et qu'il démarre (sous émulation pour ARM). Les preuves complètes
  sont celles du flux « Station », à vérifier à la main à l'étape 2.
- **Pas d'attestation de provenance GitHub** pour l'instant.
- **Un essai à blanc ne laisse pas de fichier à télécharger** : il dit seulement si la
  construction et les contrôles passent.

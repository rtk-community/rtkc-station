<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Publier une version de la Station

Cette page dit comment on fabrique les paquets de la Station et comment on en fait une version
GitHub. Elle s'adresse au mainteneur du dépôt. Le paragraphe 5 s'adresse à toute personne qui
télécharge un paquet.

**À retenir : rien ne se publie tout seul.** Le flux automatique fabrique les paquets et prépare
une version **en brouillon**, que le public ne voit pas. Une personne la relit et la publie à la
main.

**Aucune version sans signature.** Les paquets sont signés, et l'installation vérifie la
signature avant d'installer. Tant que la clé de publication n'est pas créée et déposée
(paragraphe 2), le flux refuse de créer une version, et les scripts d'installation refusent tout
paquet publié.

**État au moment où cette page est écrite :** la clé de publication n'existe pas encore, et le
flux n'a encore jamais tourné dans GitHub. Sa syntaxe et ses scripts ont été contrôlés, la
signature et sa vérification ont été essayées avec des clés jetables, mais la construction réelle
des paquets (docker, image Alpine, compilation croisée) n'a pas été rejouée. Le premier lancement
doit donc être un **essai à blanc** (paragraphe 4, étape 3).

## 1. Ce que fait le flux, et qui fait quoi

Le flux est le fichier [`.github/workflows/publication.yml`](../.github/workflows/publication.yml).
Il démarre dans deux cas seulement : une étiquette Git `v…` est poussée, ou quelqu'un le lance à
la main dans l'onglet « Actions ». Il ne démarre jamais pour une « pull request ».

| Qui | Fait quoi |
| --- | --- |
| Le mainteneur | prépare les notes et le journal, vérifie que les essais sont verts, pose l'étiquette, relit le brouillon, clique sur « Publier » |
| Le flux, tâche « version » | refuse l'étiquette si elle ne correspond pas à `c_port/station/VERSION`, si les notes manquent, si `CHANGELOG.md` ne cite pas la version, si le commit n'est pas dans `main`, si la clé publique de publication n'est pas dans le dépôt ou si un script d'installation porte une autre clé |
| Le flux, tâche « paquet » (trois fois) | construit le paquet `aarch64`, `armv7` et `x86_64` avec `c_port/station-paquet/construire.sh`, puis le relit : contenu, programme statique de la bonne architecture, qui démarre et annonce le bon numéro |
| Le flux, tâche « brouillon » | calcule `SHA256SUMS`, le signe avec la clé privée (`SHA256SUMS.sig`), vérifie cette signature avec la clé publique du dépôt et avec `install.sh --verifier`, écrit les notes, crée la version GitHub **en brouillon** avec les trois paquets, `SHA256SUMS` et `SHA256SUMS.sig` |
| Un relecteur (si l'environnement est protégé, paragraphe 2) | donne son accord avant que la tâche « brouillon » démarre |
| Le script d'installation | vérifie la signature de `SHA256SUMS`, puis l'empreinte du paquet, avant d'installer ; refuse un paquet non signé ou mal signé |
| L'utilisateur | peut refaire lui-même cette vérification sur le paquet qu'il a téléchargé (paragraphe 5) |

Les tâches « version » et « paquet » n'ont que le droit de lire le dépôt, et ne voient jamais la
clé privée. Seule la tâche « brouillon » peut écrire et reçoit la clé privée ; elle n'exécute
aucun code de construction.

## 2. Réglages à faire une fois dans GitHub

Ces réglages se font une fois, par le responsable du dépôt. Les deux premiers sont dans les
paramètres de GitHub. Les trois suivants créent la clé de publication : sans eux, aucune version
ne peut être créée.

1. **Environnement `publication`** (Settings › Environments). GitHub le crée vide au premier
   lancement s'il n'existe pas. À régler :
   - « Required reviewers » : la ou les personnes qui doivent donner leur accord ;
   - « Deployment branches and tags » : seulement les étiquettes `v*` ;
   - ne pas autoriser les administrateurs à passer outre.
2. **Protection des étiquettes `v*`** (Settings › Rules › Rulesets, cible « tags ») : création
   réservée aux mainteneurs, suppression et déplacement interdits.
3. **Créer la clé de publication.** À faire par le responsable, seul, sur son propre
   ordinateur, dans un terminal. **Jamais dans une conversation avec un assistant, jamais dans
   un message, jamais dans un journal ni une capture d'écran** : une clé privée qui a été
   affichée ou copiée ailleurs est à considérer comme perdue.

   ```sh
   umask 077
   openssl genpkey -algorithm ed25519 -out cle-publication-station.pem
   ```

   Le fichier `cle-publication-station.pem` est la **clé privée**. Elle ne doit être lisible que
   par vous (`ls -l` doit montrer `-rw-------`). Faites-en deux copies hors ligne (par exemple
   deux clés USB rangées à deux endroits). Ne la mettez ni dans le dépôt, ni dans un espace de
   stockage en ligne, ni dans un courriel.

   La **clé publique**, elle, peut être montrée à tout le monde. Pour l'afficher :

   ```sh
   printf 'ed25519:%s\n' "$(openssl pkey -in cle-publication-station.pem -pubout -outform DER | tail -c 32 | base64)"
   ```

   La réponse est une ligne de la forme `ed25519:` suivie de 44 caractères. Depuis une copie du
   dépôt, `python3 -I tools/signature_publication.py cle-publique --cle-privee cle-publication-station.pem`
   donne la même ligne.

4. **Déposer la clé privée dans GitHub**, comme secret de l'environnement `publication` (et pas
   comme secret du dépôt : seule la tâche « brouillon », après l'accord des relecteurs, doit la
   recevoir). Nom exact du secret : `CLE_PUBLICATION_STATION`. Valeur : tout le contenu du
   fichier `cle-publication-station.pem`, première ligne (« BEGIN ») et dernière ligne
   (« END ») comprises.
   - Dans GitHub : Settings › Environments › `publication` › « Add environment secret » ; ouvrir
     le fichier dans un éditeur de texte et coller son contenu.
   - Ou, avec l'outil `gh`, sans que la clé passe par l'écran ni par l'historique du terminal :

     ```sh
     gh secret set CLE_PUBLICATION_STATION --env publication --repo rtk-community/rtkc-station < cle-publication-station.pem
     ```

   GitHub ne montre plus jamais la valeur d'un secret : gardez vos copies hors ligne. Une fois
   le secret déposé et les copies faites, effacez le fichier de l'ordinateur
   (`shred -u cle-publication-station.pem`).

5. **Déposer la clé publique dans le dépôt**, par une modification relue comme les autres
   (« pull request »). Elle va à quatre endroits, qui doivent porter la même ligne : le fichier
   `deploy/station/cle-publication.pub`, et la ligne `CLE_PUBLICATION="…"` de chacun des trois
   scripts qui vérifient un paquet. Depuis la racine d'une copie du dépôt :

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

Pourquoi la clé est écrite dans les scripts : un paquet, son `SHA256SUMS` et sa signature sont
téléchargés au même endroit. Si la clé publique venait aussi de là, celui qui remplacerait le
paquet remplacerait la clé avec. Elle vient donc du dépôt, avec le script d'installation.

## 3. Numéros de version

- Le numéro de la Station est dans un seul fichier : `c_port/station/VERSION`, de la forme
  `MAJEUR.MINEUR.CORRECTIF` (par exemple `1.0.0`), sans suffixe. C'est ce que répond
  `rtkc-station --version` pour une version définitive.
- Une **version définitive** porte l'étiquette `vX.Y.Z` (par exemple `v1.0.0`).
- Une **version candidate** porte l'étiquette `vX.Y.Z-rcN` (par exemple `v1.0.0-rc1`, puis
  `v1.0.0-rc2`), avec N de 1 à 9. `X.Y.Z` doit être le numéro du fichier `VERSION`.
- Pour une version candidate, **le fichier `VERSION` ne change pas**, mais **le programme annonce
  la version candidate** : le paquet `1.0.0-rc1` contient un programme qui répond `1.0.0-rc1` à
  `--version`, dans la page, dans ses rapports et dans ses annonces au hub. Le fichier
  `CONSTRUCTION` du paquet le redit : `version : 1.0.0-rc1 (paquet 1.0.0-rc1)`, avec le commit.
- **Ordre des versions pour les mises à jour signées** (par un hub ou par l'envoi d'une archive
  signée) : `1.0.0-rc1`, puis `1.0.0-rc2`, … `1.0.0-rc9`, puis `1.0.0`. Une Station ne recule
  jamais et ne réinstalle pas la version qu'elle a déjà. Cet ordre est celui de la norme SemVer,
  que le programme applique.
- **Pas de `rc10`.** SemVer compare `rc10` comme un texte et le classerait avant `rc2` : le flux
  et `construire.sh` refusent donc tout ce qui dépasse `rc9`. S'il fallait une dixième candidate,
  relever le numéro (`1.0.1-rc1`).
- Un programme construit sur place (`make`, `--from-source`) annonce le numéro de `VERSION`, sans
  suffixe, même si aucune version définitive de ce numéro n'existe encore : une mise à jour signée
  vers une candidate ou vers la version définitive du même numéro lui sera refusée.
- Pour passer à un autre numéro (par exemple `1.0.1`), on change `c_port/station/VERSION` par une
  modification relue comme les autres. `make test` vérifie que le programme annonce bien ce
  numéro.

Ces règles sont contrôlées par `tools/version_publication.py` (lancé par le flux), par
`construire.sh`, qui refuse une version `X.Y.Z` ou `X.Y.Z-rcN` d'un autre numéro que `VERSION`,
et par `make test`, qui construit aussi un programme candidat, vérifie ce qu'il annonce, et joue
l'ordre des mises à jour signées avec une clé créée pour l'essai.
Pour essayer une étiquette avant de la poser :

```sh
python3 -I tools/version_publication.py refs/tags/v1.0.0-rc1
```

## 4. Publier, pas à pas

1. **Préparer, par une modification relue et entrée dans `main` :**
   - les notes `docs/notes-de-version/<version>.md` (par exemple `1.0.0-rc1.md`) ;
   - une ligne dans `CHANGELOG.md` qui cite la version (sans elle, le flux refuse l'étiquette) ;
   - le paragraphe « État du projet » du `README.md` : dire qu'une version candidate existe,
     qu'elle s'installe depuis le paquet téléchargé (`--binary`) ou en ligne en donnant son
     numéro (`--version X.Y.Z-rcN`), et que l'installation en ligne sans numéro ne propose que
     les versions définitives ;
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
   accord, le donner quand les trois paquets sont construits : c'est cet accord qui donne la
   clé privée à la tâche « brouillon ».
6. **Relire le brouillon** dans « Releases » : trois fichiers `.tar.gz`, un fichier `SHA256SUMS`,
   un fichier `SHA256SUMS.sig`, les notes (elles citent la clé publique), la case « pre-release »
   cochée pour une version candidate. Télécharger au moins un paquet et le vérifier comme au
   paragraphe 5. L'essayer sur une machine si possible. Si un
   paquet a été essayé sur une machine, corriger dans le brouillon la phrase des notes qui dit
   que les paquets n'ont été installés nulle part : dire sur quelle machine et ce qui a été vu.
7. **Publier** : bouton « Publish release ». C'est le seul geste qui rend la version publique.

En cas d'échec d'une tâche : la relancer (« Re-run jobs »), ou lancer le flux à la main sur
l'étiquette. Si un brouillon existe déjà pour cette étiquette, le flux refuse de l'écraser : le
supprimer d'abord (paragraphe 6).

## 5. Vérifier un paquet téléchargé

Chaque version porte trois sortes de fichiers : les paquets, `SHA256SUMS` (l'empreinte de chaque
paquet) et `SHA256SUMS.sig` (la signature de `SHA256SUMS` par la clé de publication). Vérifier un
paquet, c'est vérifier la signature de `SHA256SUMS`, puis l'empreinte du paquet.

Téléchargez depuis la page de la version, dans le même dossier : le paquet de votre machine,
`SHA256SUMS` et `SHA256SUMS.sig`.

| Machine | Paquet |
| --- | --- |
| Raspberry Pi et autres ARM 64 bits | `rtkc-station-c-<version>-aarch64-unknown-linux-musl.tar.gz` |
| Raspberry Pi et autres ARM 32 bits | `rtkc-station-c-<version>-armv7-unknown-linux-musleabihf.tar.gz` |
| PC 64 bits | `rtkc-station-c-<version>-x86_64-unknown-linux-musl.tar.gz` |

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
[`deploy/station/cle-publication.pub`](../deploy/station) du dépôt ; elle est aussi citée dans
les notes de chaque version.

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
viennent du dépôt. Comparez la clé affichée avec celle des notes de la version précédente : elle
ne change que par une annonce (paragraphe 8).

Pour installer depuis le paquet vérifié :

```sh
tar xzf rtkc-station-c-<version>-<cible>.tar.gz
cd rtkc-station-c-<version>-<cible>
cat CONSTRUCTION                      # version, commit, empreintes des programmes
less install.sh                       # le lire avant de le lancer
sudo bash install.sh --binary ./rtkc-station
```

Avec `--binary`, le script ne vérifie plus rien : il installe le programme que vous lui donnez.
C'est la seule dérogation, faite pour un programme construit sur place ou sorti d'un paquet que
vous venez de vérifier.

Sauf avec `--sans-pare-feu`, `install.sh` télécharge aussi l'outil du pare-feu depuis le dépôt
`rtkc-hub` (révision et empreinte SHA-256 fixées dans le script) : il faut `curl` et un accès à
Internet. Sans Internet, ajoutez `--sans-pare-feu` et réglez le pare-feu vous-même.

Sur une Station déjà en service, utilisez `bash mettre-a-jour.sh` à la place de la dernière ligne :
il contrôle la configuration avant tout changement et prépare le retour arrière. Laissez
`SHA256SUMS`, `SHA256SUMS.sig` et l'archive `.tar.gz` à côté du dossier décompressé : le script
refait la vérification de la signature et de l'empreinte, et s'arrête sans rien changer si elle
échoue. Ce contrôle rattrape une erreur de fichier ; il ne remplace pas la vérification
ci-dessus, faite avant de décompresser, parce que `mettre-a-jour.sh` vient du paquet lui-même.
Pour un paquet que vous avez construit vous-même (`construire.sh`), qui n'a pas de signature :
`bash mettre-a-jour.sh --paquet-non-publie`.

**Installation en ligne.** Le script télécharge sous le nom d'étiquette du flux, `vX.Y.Z` :
`sudo bash install.sh` prend la dernière version définitive publiée,
`sudo bash install.sh --version 1.0.0-rc1` une version précise, candidate comprise. Il vérifie la
signature avant d'installer. Limites : paragraphe 7.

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

- **La clé de publication n'existe pas encore.** Tant que les étapes 3 à 5 du paragraphe 2 ne
  sont pas faites, le flux refuse toute étiquette et les scripts refusent tout paquet publié.
  La signature et sa vérification n'ont été essayées qu'avec des clés jetables.
- **Il faut OpenSSL 3 sur la machine** pour vérifier une signature : c'est la version de
  Raspberry Pi OS 12 « Bookworm », de Debian 12 et d'Ubuntu 24.04. La vérification a été essayée
  avec OpenSSL 3.0.13 (Ubuntu 24.04) seulement, pas sur un Raspberry Pi. Sur un système plus
  ancien (OpenSSL 1.1), le script s'arrête et le dit : vérifiez alors le paquet sur un autre
  ordinateur, puis installez avec `--binary`.
- **La signature ne couvre que les paquets publiés.** `--from-source` construit le code de la
  branche `main` pris par `git`, et `--binary` installe ce qu'on lui donne : ni l'un ni l'autre
  ne vérifie de signature. Avec `--binary` ou `--from-source`, si aucun lanceur n'est à côté du
  script ni déjà installé, `install.sh` le télécharge depuis la branche `main`, sans contrôle.
- **`mettre-a-jour.sh` vient du paquet qu'il vérifie.** Son contrôle rattrape une erreur de
  fichier, pas un paquet fabriqué par quelqu'un d'autre : la vraie vérification est celle du
  paragraphe 5, avant de décompresser.
- **Installation en ligne : jamais essayée contre GitHub.** `deploy/station/install.sh` et le
  flux utilisent la même forme d'étiquette, `vX.Y.Z` (l'ancienne forme `station-vX.Y.Z` n'existe
  plus : aucune version n'a été publiée sous ce nom). C'est vérifié par un essai sur PC, avec un
  faux serveur ; le téléchargement réel ne pourra être essayé qu'après la première version
  publiée. Trois limites : sans `--version`, le script suit la « dernière version » de GitHub,
  qui n'est jamais une version candidate ni un brouillon ; une candidate se demande par
  `--version X.Y.Z-rcN` ; et tant que la clé de publication n'est pas écrite dans le script, il
  refuse toute installation en ligne (paragraphe 2).
- **Mise à jour signée d'une candidate : essayée sur PC seulement.** Le programme d'une version
  candidate annonce `X.Y.Z-rcN`, et l'ordre des versions (paragraphe 3) est joué par les essais
  du programme, avec une clé créée pour l'essai. Le passage réel d'une candidate à la suivante ou
  à la version définitive, par un vrai hub ou par l'envoi d'une archive signée dans la page, n'a
  été fait sur aucune Station. Le passage depuis le paquet téléchargé, avec
  `bash mettre-a-jour.sh` (paragraphe 5), reste possible dans tous les cas.
- **Neuf candidates au plus par numéro** (`rc1` à `rc9`, paragraphe 3).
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

## 8. Clé de publication : perte, vol, remplacement

Clé publique en service : aucune pour l'instant (paragraphe 2, étapes 3 à 5). Quand elle
existera, elle sera écrite ici, avec sa date, et chaque remplacement y ajoutera une ligne.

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

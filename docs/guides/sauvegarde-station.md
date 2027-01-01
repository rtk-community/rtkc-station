# Sauvegarder les données de la Station (PC local, Google Drive, OneDrive)

## Le plus simple : un fichier, depuis la page

**Garder.** Système › Sauvegardes, « Télécharger mes réglages ». Un seul fichier contient toute la
base : position, antenne, récepteurs, casters, alertes, liaison au hub et leurs mots de passe. Rangez-le
hors du boîtier, et refaites-le après un changement. N'y sont pas : les enregistrements, le mot de passe
de la page et celui de la machine.

Pour une [liaison en un clic](liaison-station.md), la clé privée, la demande en cours, le jeton et
le mot de passe de publication restent sur le boîtier. Cette règle vaut aussi pour les sauvegardes
chiffrées. Après une restauration sur un autre boîtier, ouvrez **Réglages › Appairage** et faites une
nouvelle demande. Une liaison déjà présente sur le boîtier de destination garde sa propre identité.

- **Avec les mots de passe** (réglage de départ) : ils y sont **en clair**. Gardez ce fichier pour vous.
- **Sans** : pour demander de l'aide. Le fichier contient encore la position de la base et l'adresse de
  courriel des alertes. À la restauration, les mots de passe seront à ressaisir, sauf ceux que le même
  boîtier a encore pour le même destinataire.

**Protégez la sauvegarde.** Télécharger ce fichier, avec ou sans mots de passe, ou restaurer un
fichier, demande le mot de passe de la page. S’il n’existe pas encore, la page propose de le
choisir à ce moment-là. La page utilise HTTP. Téléchargez le fichier sur un réseau de confiance.

**Restaurer.** Sur une Station en service, ouvrez **Système › Sauvegardes › Choisir mon fichier**.
Sur une Station neuve, choisissez **J’ai déjà un fichier de réglages** sur l’Accueil.
La version 1.0.0-rc.2 ne propose pas encore cette restauration depuis la page.
La Station reconnaît
toute seule son propre fichier ou un `settings.conf` de RTKBase, montre ce qu'elle reprend, ce qu'il
reste à compléter et ce qu'elle ne reprend pas. Rien n'est écrit avant le dernier bouton :

- **Restaurer et envoyer** : la base recommence à émettre après le redémarrage (environ 20 s) ;
- **Restaurer sans envoyer** : si l'ancienne base émet encore. Deux bases sous le même nom faussent les
  rovers. Les envois se rallument ensuite dans Réglages, et la liaison au hub est à refaire.

Un champ de mot de passe laissé vide n'empêche rien : cet envoi reste arrêté, le reste est restauré. Le
mot de passe de la page et la clé des mises à jour envoyées depuis la page ne sont jamais remplacés. Sur
une Station en service, une copie des réglages d'avant est gardée sur le boîtier.

**Mises à jour par le hub.** Si le fichier donne à un hub le droit d'installer des mises à jour, l'aperçu
montre ce hub, ce qu'il pourrait installer et sa clé. Ce droit reste coupé tant que vous ne cochez pas
« Autoriser ces mises à jour ». Cochez-le pour remplacer un boîtier par sa propre sauvegarde ; laissez-le
coupé pour un fichier reçu de quelqu'un d'autre.

La suite de ce guide décrit la sauvegarde chiffrée **automatique**, facultative.

À faire **une fois**, à l'installation. Ensuite la Station sauvegarde toute seule. Rien de la suite
n'est allumé par défaut : tant que la section `[backup]` de `station.toml` est absente ou en
commentaire, la Station ne sauvegarde et n'envoie rien nulle part.

**Stockage conseillé.** La Station fonctionne sur carte SD. Les enregistrements jour et nuit et
les calculs de position écrivent souvent sur le disque. Pour limiter l’usure de la carte, préférez
un **SSD sur le port USB 3 bleu** ou un **NVMe** si la machine le permet. Installez si possible
le système et les enregistrements sur ce disque. Sinon, gardez le système sur la carte et placez
les enregistrements et les fichiers de calcul sur le disque. Utilisez l’alimentation officielle du
Raspberry Pi. Gardez une sauvegarde des réglages sur un autre support.

## 1. Ce qui est sauvegardé

Dans une archive **chiffrée** (programme `age`), la Station met :

| Donnée | Où elle est |
| --- | --- |
| Position de la base : coordonnées corrigées (`llh` ou `ecef`), hauteur d'antenne (`antenna_height_m`), type d'antenne (`antenna`) | `station.toml` |
| Point de montage (`mountpoint`), casters, récepteurs, tous les réglages | `station.toml` |
| Copies de `station.toml` d'**avant chaque correction** (on peut revenir en arrière) | à côté de `station.toml` |
| Mots de passe, jetons, certificats | dossier `secrets/` |
| Autres fichiers nommés dans `station.toml` (mot de passe, jeton ou certificat rangé hors de `secrets/`) | sous leur nom dans l'archive ; `ailleurs/` et le chemin écrit dans `station.toml` s'ils sont hors du dossier de la configuration |
| Journaux (`corrections.jsonl`, `firmware.jsonl`, `backups.jsonl`…), curseurs du hub, sauvegardes de configuration des récepteurs | dossier d'état |

**Pas sauvegardés** : les programmes, les firmwares des récepteurs, les enregistrements RINEX et
RTCM (trop gros ; pour eux, voir le réglage `push` d'une sortie `rinex` (`[[pipeline.output]]`) dans `station.example.toml`).

Si un fichier attendu n'a pas pu être lu (droits d'un autre compte, fichier trop gros), l'archive est
faite avec tout le reste, et le résultat dit « archive incomplète », le nom du fichier et la raison :
dans l'historique de la page **Sauvegardes**, dans `backups.jsonl` et dans le journal. À corriger :
ce fichier manquerait à la restauration. Dans `secrets/` et `receiver/`, sont aussi laissés de côté et
signalés de la même façon : les dossiers cachés (nom qui commence par un point), les fichiers `.part`,
les liens, et ce qui est rangé à plus de deux sous-dossiers de profondeur (`secrets/a/b/c/`). Un fichier
nommé dans `station.toml` est pris même dans ces cas.

## 2. Pourquoi c'est sans risque d'envoyer ça dans un cloud

La Station chiffre l'archive **avant** de l'envoyer, avec votre **clé publique**. La clé privée
(celle qui déchiffre) reste sur votre ordinateur, jamais sur la Station. Google ou Microsoft ne
voient qu'un fichier illisible : ni la position de la base, ni les mots de passe. Si le compte
cloud est piraté, l'archive reste illisible.

**Attention : perdre la clé privée = perdre les sauvegardes.** Gardez-en une copie à part (clé USB
rangée, gestionnaire de mots de passe). Ne la mettez jamais dans le même cloud que les archives.

## 3. Étape 1 : créer la paire de clés (sur votre PC, pas sur la Station)

Sur votre PC (Windows : dans WSL ; Linux ou Mac : dans un terminal), avec le programme `age` :

```bash
age-keygen -o cle-station.txt
```

Le fichier `cle-station.txt` contient la clé **privée** ; la ligne « Public key: age1… » affichée
à l'écran est la clé **publique**. Notez la clé publique : c'est elle qu'on donne à la Station.
Sans `age` sur le PC, on peut aussi la créer avec la Station :
`rtkc-station --backup-keygen cle-station.txt`, puis copier `cle-station.txt` sur le PC et
l'**effacer de la Station**.

## 4. Étape 2 : copie locale (clé USB, second disque, ou dossier réseau du PC)

Dans `station.toml` :

```toml
[backup]
dir = "/media/usb/rtkc-station"   # clé USB ou second disque branché sur la Station
recipients = ["age1…"]                  # votre clé PUBLIQUE
every_h = 24
keep = 14
```

**Autoriser ce dossier.** Le service n'a le droit d'écrire que dans ses propres dossiers. Sans les
commandes ci-dessous, chaque sauvegarde échoue (« Read-only file system » dans l'historique), et l'envoi
au loin avec elle. Clé USB branchée et montée, sur la Station :

```bash
sudo install -d -m 0700 -o rtkc -g rtkc /media/usb/rtkc-station
```

```bash
sudo mkdir -p /etc/systemd/system/rtkc-station.service.d
```

```bash
printf '[Service]\nReadWritePaths=-/media/usb/rtkc-station\n' |
  sudo tee /etc/systemd/system/rtkc-station.service.d/sauvegarde.conf
```

```bash
sudo systemctl daemon-reload
```

```bash
sudo systemctl restart rtkc-station
```

Mettez votre propre chemin s'il est différent, aux deux endroits comme dans `dir`. La diffusion s'arrête
le temps du redémarrage. Le tiret devant le chemin laisse la Station démarrer sans la clé ; une clé
branchée après demande de relancer le service. Sur une clé en FAT ou exFAT, la première commande peut
refuser de donner le dossier à `rtkc` : c'est au montage qu'il faut choisir ce compte (option `uid=`).

Pour avoir la copie **sur votre PC** : soit vous recopiez de temps en temps le dossier de la clé
USB, soit vous montez un dossier partagé du PC sur la Station et vous mettez son chemin dans `dir`.
Les archives restent chiffrées dans tous les cas.

**Combien de copies restent.** La Station garde les `keep` dernières et efface les plus anciennes
des siennes, dans `dir` comme dans le cloud. Chaque archive porte le nom de la Station, un
identifiant propre à cette installation et la date :
`rtkc-station-ma-base-0123456789abcdef-20261224T093000Z.tar.gz.age`. Plusieurs Stations peuvent donc
partager le même dossier ou le même dépôt, même si leurs noms se ressemblent : aucune n'efface les
archives d'une autre. L'identifiant est tiré à la première sauvegarde et gardé dans le fichier
`sauvegarde-id` du dossier d'état.

- Archives d'avant cette version (sans identifiant) : elles restent valables et se restaurent de la
  même façon. La Station n'efface que celles que son propre journal (`backups.jsonl`) nomme ; les
  autres se retirent à la main.
- Changement de nom de la Station : les archives à l'ancien nom ne sont plus effacées, à retirer à
  la main.
- Station réinstallée, ou dossier d'état perdu : la Station prend un nouvel identifiant. Les archives
  d'avant restent, dans `dir` comme dans le cloud ; gardez-les tant que la nouvelle installation n'est
  pas contrôlée, puis retirez-les à la main.
- Dossier d'état plein ou en lecture seule : l'historique dit que l'identifiant n'a pas pu être
  enregistré. Si la Station redémarre avant que ce soit réparé, les archives faites pendant la panne
  sont aussi à retirer à la main. Fichier `sauvegarde-id` abîmé : il est remplacé, et l'historique le dit.
- Carte SD recopiée pour une deuxième Station : effacez `sauvegarde-id` sur la copie, Station
  arrêtée, sinon les deux ont le même identifiant.

## 5. Étape 3 : copie dans le cloud (Google Drive ou OneDrive)

La Station envoie vers le cloud avec **rclone**. Les identifiants du cloud restent dans la
configuration de rclone, jamais dans `station.toml`.

Sur la Station :

```bash
sudo apt install rclone
```

```bash
sudo -u rtkc -H rclone config
```

`-u rtkc -H` est nécessaire : la Station tourne sous le compte `rtkc` et ne lit que la configuration de
ce compte, `/var/lib/rtkc-station/.config/rclone/rclone.conf`. Avec `sudo rclone config`, comme le disait
ce guide auparavant, le réglage va dans le dossier de `root`, que la Station ne peut pas lire : voir
« rclone est déjà réglé, mais rien ne part » plus bas.

Dans `rclone config` : « n » (nouveau dépôt), un nom (par exemple `monnuage`), puis le type
**drive** pour Google Drive ou **onedrive** pour OneDrive. Rclone vous donne ensuite un lien à
ouvrir dans le navigateur de votre PC pour accepter l'accès avec votre compte ; recopiez le code
qu'il demande. (La Station n'a pas de navigateur : rclone propose cette méthode « sans écran ».)

Puis dans `station.toml` :

```toml
[backup]
dir = "/media/usb/rtkc-station"
remote = "monnuage:rtkc/ma-station"   # nom du dépôt rclone : dossier dans votre cloud
recipients = ["age1…"]
every_h = 24
keep = 14
```

Les deux destinations (`dir` et `remote`) peuvent être utilisées en même temps : la meilleure
protection est une copie locale **et** une copie cloud. Pour le cloud seul, retirez la ligne `dir`.

Si le cloud ne répond pas, la Station renvoie la même archive à chaque nouvel essai (toutes les
heures), jusqu'à la sauvegarde suivante : une longue panne n'use pas les copies locales des jours
précédents. Si l'envoi réussit mais que les anciennes archives du cloud ne peuvent pas être effacées
(compte sans droit de suppression, par exemple), l'historique le dit.

L'envoi des fichiers RINEX (`push`) passe par la même configuration de rclone.

### rclone est déjà réglé, mais rien ne part

L'historique des sauvegardes dit « didn't find section in config file » : rclone a été réglé pour `root`
au lieu de `rtkc`. Ces commandes recopient le réglage pour la Station, sans rien redemander au cloud :

```bash
sudo test -s /root/.config/rclone/rclone.conf &&
sudo cat /root/.config/rclone/rclone.conf | sudo -u rtkc sh -c 'umask 077; set -C
  mkdir -p /var/lib/rtkc-station/.config/rclone &&
  cat > /var/lib/rtkc-station/.config/rclone/rclone.conf'
```

- Une configuration déjà présente pour `rtkc` n'est **jamais remplacée** : la commande répond « File
  exists » (ou « cannot overwrite ») et ne change rien. Ajoutez alors le dépôt qui manque avec
  `sudo -u rtkc -H rclone config`.
- L'original reste dans le dossier de `root`. Ni `station.toml` ni les autres réglages ne changent, et la
  Station n'a pas à redémarrer. Contrôle : `sudo -u rtkc -H rclone listremotes`, puis l'étape 4.
- Rien ne se passe ? Le réglage est ailleurs. `sudo rclone config file`, ou `rclone config file` sans
  `sudo`, donne son chemin, à mettre à la place des deux premiers de la commande.
- Un réglage qui nomme un autre fichier (clé SSH, compte de service Google) : ce fichier doit aussi être
  lisible par `rtkc`. Une configuration de rclone protégée par un mot de passe ne marche pas : la Station
  ne peut pas le saisir.
- Vos envois marchent déjà, par exemple avec `RCLONE_CONFIG` dans le service : ne changez rien.

Cette configuration contient l'accès à votre cloud. Elle n'est ni dans le fichier de réglages ni dans les
archives : sur une Station refaite, il faut refaire `sudo -u rtkc -H rclone config`. Une désinstallation
avec `--purge` l'efface.

Cette étape est une **action réelle** (la Station contacte un service extérieur) : à ne faire
qu'avec l'accord du propriétaire de la base. Rappel pour la vie privée : la position d'une base
peut être sensible ; l'archive est chiffrée, mais indiquez ce stockage dans votre politique de
confidentialité si la base n'est pas qu'à vous.

## 6. Étape 4 : essayer tout de suite

Sur la Station :

```bash
sudo -u rtkc -H env STATION_BASE_DIR=/var/lib/rtkc-station \
  rtkc-station --config /etc/rtkc-station/station.toml --backup-now
```

Cette commande n'a pas les limites du service : elle peut réussir alors que la sauvegarde automatique
échoue. Regardez donc aussi l'historique le lendemain, ou sept minutes après avoir relancé le service.

C'est le compte et le dossier d'état du service : la copie contient tout, et elle compte dans les `keep`
archives gardées. Sans `STATION_BASE_DIR`, la commande prend le dossier de `station.toml` comme dossier
d'état : elle oublie les journaux, et range ses archives sous un autre identifiant, que le service
n'efface pas.

L'état (dernière sauvegarde, destinations, erreur éventuelle) s'affiche en bas de l'onglet **État**
de la Station ; le détail est dans `backups.jsonl`. Vérifiez que l'archive apparaît dans le dossier
`dir` **et** dans votre Google Drive ou OneDrive.

## 7. Étape 5 : essayer la restauration (une fois, pour être sûr)

Sur votre PC, avec la clé privée :

```bash
rtkc-station --list-backup archive.age --identity cle-station.txt
```

```bash
rtkc-station --restore-backup archive.age --identity cle-station.txt --to dossier-neuf
```

La restauration se fait dans un **dossier neuf** : rien n'est remplacé sur la Station, et chaque
fichier est vérifié (SHA-256). On recopie ensuite à la main ce qu'il faut, **Station arrêtée**.
Sans le programme de la Station : `age -d -i cle-station.txt archive.age | tar xz`.

## 8. En cas de panne : refaire une Station à l'identique

**Avec le fichier de réglages** : installez une Station neuve, ouvrez sa page, touchez « J'ai déjà un
fichier de réglages » et donnez le fichier. Vérifiez l'aperçu, puis restaurez.

**Avec l'archive chiffrée** :

1. Installer une Station neuve (guide [installer-station.md](installer-station.md)).
2. Récupérer la dernière archive (clé USB, Google Drive ou OneDrive).
3. La restaurer dans un dossier neuf (étape 5 ci-dessus).
4. Station arrêtée, recopier `station.toml` et `secrets/`, et les fichiers de `ailleurs/` à leur
   chemin d'origine ; relancer.
5. Contrôler dans la Station : coordonnées de la base, hauteur et type d'antenne, point de montage.

## 9. Ce qui n'a pas été essayé

- Le texte vient du manuel (§ 14) et de l'aide du programme ; je n'ai **pas** fait de sauvegarde
  vers un vrai Google Drive ou OneDrive (il faut un compte et l'accord du propriétaire). Les commandes
  des étapes 3 et 4 sont essayées avec un dossier de la machine à la place du cloud
  (`deploy/station/test-sauvegarde-rclone.py`).
- Les menus exacts de `rclone config` changent d'une version à l'autre : suivez les questions
  affichées.

Source : `docs/manuel/fr/manuel.md` (« Sauvegarde automatique chiffrée »),
`c_port/station-cli/src/st_cli_usage.inc` (options), `deploy/station/station.example.toml`
(`[station]`, `[backup]`), `c_port/station-diag/src/st_backup.c` (fichiers pris).

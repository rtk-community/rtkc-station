# Fonction : la liste des antennes de l'IGS dans la Station

L'**IGS** (International GNSS Service) publie un fichier qui décrit les antennes GNSS du commerce
(`igs20.atx`). Avec ce fichier, la Station propose le **nom exact de votre antenne** dans une
liste, et remplit tout seul son décalage (le centre de phase).

**Une nouvelle installation télécharge ce fichier**, sauf si vous répondez « n ». Une Station déjà
installée garde son réglage.

## 1. Pourquoi un téléchargement

L'IGS souhaite que chacun ait **la dernière version** de son fichier, et n'a pas accepté que le
projet en distribue un extrait. La Station ne livre donc plus de liste : elle sait lire le fichier
de l'IGS que vous téléchargez.

Source : `CHANGELOG.md` (retrait de l'extrait de la liste des antennes ; téléchargement de la
liste des antennes de l'IGS), `c_port/station-antennes/README.md`.

## 2. Avant de commencer : quelle Station ?

Cette fonction est propre à la **nouvelle Station** (écrite en C). Avec la Station d'avant, la page
reste en saisie libre du nom d'antenne, sans bloc de réglage.

Source : `c_port/station-antennes/README.md` (Page).

## 3. L'allumer

**À l'installation.** Le script `deploy/station/install.sh` pose la question :

```text
Télécharger la liste des antennes de l'IGS ? [O/n]
```

La réponse par défaut est **oui**. Pour ne rien télécharger :

```bash
sudo bash install.sh --antennes-igs non
```

Avec `--yes` (installation sans question), la réponse est **oui**. Une mise à jour garde le réglage
déjà en place.

**Plus tard, dans la page de la Station.** **Réglages › Station › Liste des antennes de l'IGS** :

1. connectez-vous avec le mot de passe de la Station ;
2. allumez le téléchargement ;
3. si besoin, changez l'**adresse** du fichier (`http://` ou `https://` seulement, 512 caractères
   au plus) ; le bouton **Revenir à l'adresse par défaut** remet
   `https://files.igs.org/pub/station/general/igs20.atx` ;
4. **Mettre à jour maintenant** lance le téléchargement.

Rien n'est retenté de lui-même : le téléchargement se fait par ce bouton, ou au démarrage quand
il est allumé et qu'il n'y a pas encore de liste.

Source : `deploy/station/install.sh` (`--antennes-igs`, `--antennes-adresse`),
`c_port/station-antennes/README.md` (Téléchargement).

## 4. Ce qui est vérifié, ce qui est gardé

- Le fichier reçu est contrôlé : taille bornée (64 Mio), format ANTEX reconnu, fichier complet.
  En cas d'échec, la **liste en service reste** et l'erreur s'affiche (« le serveur répond 404 »,
  « fichier incomplet », « trop gros »…).
- La Station garde la **liste des noms** et leurs décalages dans `antennes-igs.json`, avec la
  source, l'adresse, l'édition, l'empreinte (SHA-256), la taille et la date. Le fichier ANTEX
  lui-même n'est pas gardé.
- Le réglage est dans `antennes.toml`, à côté de `station.toml`
  (`/etc/rtkc-station/` en service).
- Chaque changement de réglage est noté au journal de la Station.

Source : `c_port/station-antennes/README.md`.

## 5. Sans la liste

Le nom de l'antenne se **saisit à la main**, comme avant. La page affiche un lien vers l'IGS, citée
comme source.

Source : `c_port/station-antennes/README.md` (Page), `CHANGELOG.md`.

## 6. Ne rien télécharger

- `telechargement = false` dans `antennes.toml`, ou le même choix dans la page : aucun contact
  extérieur.
- Un réglage illisible ou une adresse refusée **éteint** aussi le téléchargement (signalé au
  journal).

Source : `c_port/station-antennes/README.md`, `deploy/station/install.sh`.

## 7. À ne pas confondre : l'antenne côté hub

Le hub télécharge, lui, le même fichier de l'IGS à son installation (`data/antex/igs20.atx`) pour
ses calculs. S'il n'y arrive pas, il faut le déposer à la main dans `data/antex/`.

Source : `deploy/install.sh` (fichier ANTEX), `docs/manuel/fr/manuel.md` § 2.

## 8. Ce que le dépôt ne précise pas

- Le téléchargement n'a pas été essayé contre le vrai site de l'IGS (essais sur de faux serveurs,
  sur la machine elle-même).
- La lecture du format ANTEX 2.0 reste à vérifier sur la notice et sur un vrai fichier 2.0.

Source : `CHANGELOG.md`, `c_port/station-antennes/README.md` (ANTEX 2.0).

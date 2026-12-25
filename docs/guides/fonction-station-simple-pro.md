# Fonction : une seule Station

Il n'y a qu'**un seul programme**, `rtkc-station`, pour tout le monde. Il n'y a ni édition ni mode à
choisir : les anciennes éditions « Station » et « Station Master », puis les modes « simple » et
« pro », n'existent plus.

## 1. Ce que cela veut dire

- **Toutes les fonctions sont disponibles d'origine** : jusqu'à 4 récepteurs, enregistrement
  horaire, entrée de secours, [contrôle croisé](fonction-controle-croise.md), tous les casters.
- **Une installation neuve commence avec un récepteur.** Vous ajoutez les autres quand vous les
  branchez : un récepteur branché en plus est proposé dans la page Réglages, jamais ajouté tout
  seul.
- **Vous choisissez le rôle de chaque récepteur** : principal, secours, contrôle croisé,
  enregistrement. Rien n'est attribué automatiquement.

Source : `docs/station/INSTALLATION.md` § 3, `deploy/station/station.example.toml`.

## 2. Vous avez une installation plus ancienne

Elle garde tous ses réglages et toutes ses fonctions :

- une ancienne ligne `mode = "simple"` ou `mode = "pro"` de `station.toml` est acceptée et sans
  effet : vous pouvez la laisser ;
- les commandes notées avec l'ancien nom (`rtkc-station-master …`) marchent encore sur une
  ancienne Station Master ;
- l'ancienne option `--edition` d'`install.sh` est acceptée, mais inutile. Le script ne pose plus de
  question sur l'édition.

## 3. Mettre à jour depuis le paquet

[Vérifiez d'abord le paquet](../publication.md#5-vérifier-un-paquet-téléchargé). Puis, en gardant
l'archive, `SHA256SUMS` et `SHA256SUMS.sig` à côté du dossier décompressé :

```bash
tar xzf rtkc-station-c-<version>-<cible>.tar.gz
cd rtkc-station-c-<version>-<cible>
bash mettre-a-jour.sh
```

- Le script contrôle d'abord la configuration avec le nouveau programme ; s'il refuse, **rien n'est
  changé**.
- S'il vient d'un paquet d'avant le programme unique, il s'arrête et demande l'option
  `--vers-programme-unique` ([détails](../exploitation/station-unique.md)).
- Pour une Station installée à côté d'une ancienne installation, ajoutez `--sans-reprise`, sans
  retirer `--sans-pare-feu` si vous l'utilisez.
- Il garde une copie de tout dans `~/station-avant-maj-<date>-…/`, avec un script de retour :

```bash
sudo bash ~/station-avant-maj-<date>-…/retour-arriere.sh
```

Coupure : quelques secondes. La configuration, les secrets et les données ne sont pas réécrits.

Source : `c_port/station-paquet/mettre-a-jour.sh`, `docs/exploitation/station-unique.md`.

## 4. Ce qui n'a pas été essayé

Les essais sont faits sur un PC, avec de faux récepteurs. Aucun essai de ce passage n'est consigné
dans ce dépôt sur un vrai Raspberry Pi, avec de vrais récepteurs et un vrai hub.
